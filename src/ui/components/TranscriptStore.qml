import QtQuick
import VideoEditor 1.0

// The texts of the clips' speech, by file: one place for both Clip Monitors.
// Speech (core/speech/Speech.h) recognises and has the files; here is what is
// shown, corrected and undone. Every change is written at once.
// text = { lang, model, done, lines: [{ s, e (seconds), text, edited }] }
QtObject {
    id: store
    property int revision: 0                // the text of a file changed, came or went
    property var texts: new Map()           // file -> text, null = there is none
    readonly property string running: Speech.running        // the file being transcribed
    readonly property real progress: Speech.progress
    readonly property string stage: Speech.stage
    property var notes: new Map()           // file -> what to know about the last try
    signal lineAdded(string file)

    readonly property var languages: Speech.languages       // [{code, name}]
    readonly property var models: AiModels.models.filter(function(m) { return m.info.task === "speech" })
    property string language: known(languages.map(function(l) { return l.code }), Backend.getSetting("transcript/language", ""), "")
    property string model: known(models.map(function(m) { return m.modelId }), Backend.getSetting("transcript/model", ""), "whisper-large-v3")
    readonly property var modelItem: models.filter(function(m) { return m.modelId === model })[0] || null
    property bool testing: false            // automated tests: no real model
    readonly property bool ready: testing || (!!modelItem && modelItem.state === "ready")
    function known(list, value, other) { return list.indexOf(value) >= 0 ? value : other }
    function setLanguage(code) { language = code; Backend.setSetting("transcript/language", code) }
    function setModel(id) { model = id; Backend.setSetting("transcript/model", id) }
    function languageName(code) { var l = languages.filter(function(x) { return x.code === code })[0]; return l && code !== "" ? l.name : code }

    // Another project, or the same one from its file.
    function open(dir) {
        Speech.open(dir)
        texts = new Map()
        notes = new Map()
        steps = new Map()
        revision++
    }
    function of(file) {
        if (file === "") return null
        if (!texts.has(file)) { var t = Speech.load(file); texts.set(file, t.lines ? t : null) }
        return texts.get(file)
    }
    function put(file, text) {
        texts.set(file, text)
        if (!Speech.save(file, text || {})) notes.set(file, "The transcript could not be written into the project's folder.")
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

    property bool stepped: false            // this run began with a step that can be undone
    function transcribe(file) {
        if (running !== "" || file === "") return
        var why = Speech.start(file, model, language)
        notes.set(file, why)
        if (why === "") {
            stepped = !!of(file)
            if (stepped) rememberText(file, "Transcribe Again")
            texts.set(file, { lang: language, model: model, done: false, lines: [] })
        }
        revision++
    }
    function cancel() { Speech.cancel() }
    property Connections speech: Connections {
        target: Speech
        function onLines(file, lines) {
            var t = store.of(file)
            if (!t) return
            for (var i = 0; i < lines.length; i++) { t.lines.push(lines[i]); store.lineAdded(file) }
            store.put(file, t)
        }
        function onLanguage(file, code) { var t = store.of(file); if (t) t.lang = code }
        function onRestarted(file) { var t = store.of(file); if (t) t.lines = []; store.revision++ }
        // Stopped or failed: the lines that are ready stay; without any, it is as before.
        function onFinished(file, ok, note) {
            var t = store.of(file)
            store.notes.set(file, note)
            if (t && t.lines.length > 0) { t.done = ok && note !== "Stopped before the end."; store.put(file, t) }
            else {
                if (ok && note === "") store.notes.set(file, "No speech was found.")
                if (store.stepped) store.steps.get(file).pop().back()
                else store.put(file, null)
            }
            store.revision++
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
    function remove(file) { if (running === file || !of(file)) return; rememberText(file, "Delete Transcript"); put(file, null); revision++ }

    function loadSubtitles(file, path) {
        if (running === file) return
        var r = Speech.readSubtitles(path)
        notes.set(file, r.ok ? "" : r.message)
        if (r.ok) { rememberText(file, "Load Subtitles"); put(file, { lang: "", model: "", done: true, lines: r.lines }) }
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
