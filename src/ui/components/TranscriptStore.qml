import QtQuick
import VideoEditor 1.0

// The texts of the clips' speech, by file: one place for both Clip Monitors.
// UI-first round: "transcribing" makes sample lines, nothing is recognised,
// and nothing is saved (the engine and the files come next).
// text = { lang, model, done, lines: [{ s, e (seconds), text, edited }] }
QtObject {
    id: store
    readonly property bool sample: true
    property int revision: 0                // the text of a file changed, came or went
    property var texts: new Map()
    property string running: ""             // the file being transcribed
    property real progress: 0
    signal lineAdded(string file)

    readonly property var languages: ["Detect automatically", "Hungarian", "English", "German", "French", "Italian", "Spanish"]
    readonly property var models: ["Whisper large v3", "Whisper large v3 turbo", "BuzzASR (one language)"]
    property string language: Backend.getSetting("transcript/language", "Detect automatically")
    property string model: Backend.getSetting("transcript/model", "Whisper large v3")
    onLanguageChanged: Backend.setSetting("transcript/language", language)
    onModelChanged: Backend.setSetting("transcript/model", model)

    function of(file) { return texts.get(file) || null }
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
        var old = texts.get(file) ? JSON.stringify(texts.get(file)) : ""
        remember(file, label, function() { if (old === "") texts.delete(file); else texts.set(file, JSON.parse(old)) })
    }

    readonly property var sentences: ["Good morning, we are at the top of the pass.", "Look at that view!", "We came up from the other side of the valley, it took about two hours with the stops.",
        "The road was better than I expected.", "Wait a moment.", "Now the camera is running.", "From here it is all downhill, then we stop for a coffee in the first village.", "All right, let us go."]
    property var wanted: []
    property int at: 0
    function transcribe(file, seconds) {
        if (running !== "" || !(seconds > 0)) return
        var t = 0.6, out = []
        for (var i = 0; t < seconds - 0.8 && i < 400; i++) {
            var text = sentences[i % sentences.length], d = Math.min(seconds - t, 0.8 + text.length * 0.055)
            out.push({ s: t, e: t + d, text: text, edited: false })
            t += d + [0.3, 0.2, 2.4, 0.3, 4.2, 0.2][i % 6]
        }
        if (of(file)) rememberText(file, "Transcribe Again")
        wanted = out
        at = 0
        texts.set(file, { lang: language, model: model, done: false, lines: [] })
        progress = 0
        running = file
        revision++
        work.start()
    }
    function finish() {
        var t = of(running)
        if (t) t.done = true
        running = ""
        work.stop()
        revision++
    }
    // Stopped: the lines that are ready stay.
    function cancel() { if (running === "") return; if (of(running).lines.length === 0) texts.delete(running); finish() }
    property Timer work: Timer {
        interval: 120; repeat: true
        onTriggered: {
            if (store.at < store.wanted.length) {
                store.of(store.running).lines.push(store.wanted[store.at++])
                store.progress = store.at / store.wanted.length
                store.lineAdded(store.running)
            } else store.finish()
        }
    }
    function setLine(file, i, text) {
        var t = of(file)
        if (!t || !t.lines[i] || t.lines[i].text === text) return
        rememberText(file, "Correct Line")
        t.lines[i].text = text
        t.lines[i].edited = true
        revision++
    }
    function remove(file) { if (running === file || !of(file)) return; rememberText(file, "Delete Transcript"); texts.delete(file); revision++ }
}
