import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "HistoryWho.js" as Who

// Filters of the undo history: date range, who made the step, words. Used by
// the History window and the History tab of Project Settings.
//   allRows: HistoryList rows; rows: those that match. The "start" row (ts 0)
//   is only there without a filter.
RowLayout {
    id: filter
    property var allRows: []
    readonly property bool filtered: from.text !== "" || to.text !== "" || search.text !== "" || by !== ""
    property string by: ""                 // HistoryWho.key(), "" = everyone
    property alias searchField: search
    // "You" first, then the others by name
    readonly property var people: {
        var seen = {}, out = []
        allRows.forEach(function(r) {
            var k = Who.key(r)
            if (r.ts > 0 && !seen[k]) { seen[k] = true; out.push({ key: k, name: Who.name(r) }) }
        })
        out.sort(function(a, b) {
            return (b.key === "user:You") - (a.key === "user:You") || a.name.localeCompare(b.name) })
        // a filter stays, also when nothing it matches is left
        if (by !== "" && !seen[by]) out.push({ key: by, name: by.substring(by.indexOf(":") + 1) })
        return [{ key: "", name: "Everyone" }].concat(out)
    }
    readonly property var rows: {
        var first = from.value, last = to.value, who = by
        var words = search.text.trim().toLowerCase().split(/\s+/).filter(function(w) { return w !== "" })
        if (!filtered) return allRows
        return allRows.filter(function(r) {
            if (!(r.ts > 0)) return false
            var day = Qt.formatDate(new Date(r.ts), "yyyy-MM-dd")
            if ((first !== "" && day < first) || (last !== "" && day > last)) return false
            if (who !== "" && Who.key(r) !== who) return false
            var t = (r.label + " " + (r.timeline || "") + " " + Who.name(r)).toLowerCase()
            return words.every(function(w) { return t.indexOf(w) >= 0 })
        })
    }
    readonly property string countText: {
        var all = allRows.filter(function(r) { return r.ts > 0 }).length
        return filtered ? rows.length + " of " + all + " operations" : all + (all === 1 ? " operation" : " operations")
    }
    function clear() { from.text = ""; to.text = ""; search.text = ""; by = "" }

    spacing: 8

    Label { text: "From"; color: "#aaaaaa"; font.pixelSize: 12 }
    DateField { id: from; objectName: "historyFrom"; placeholder: "YYYY-MM-DD" }
    Label { text: "to"; color: "#aaaaaa"; font.pixelSize: 12 }
    DateField { id: to; objectName: "historyTo"; placeholder: "YYYY-MM-DD" }
    Label { text: "By"; color: "#aaaaaa"; font.pixelSize: 12 }
    ComboBox {
        id: who
        objectName: "historyBy"
        Layout.preferredWidth: 130
        font.pixelSize: 12
        textRole: "name"
        model: filter.people
        currentIndex: Math.max(0, filter.people.findIndex(function(p) { return p.key === filter.by }))
        onActivated: function(i) {
            if (filter.people[i]) filter.by = filter.people[i].key
            currentIndex = Qt.binding(function() {
                return Math.max(0, filter.people.findIndex(function(p) { return p.key === filter.by })) })
        }
    }
    TextField {
        id: search
        objectName: "historySearch"
        Layout.fillWidth: true
        Layout.minimumWidth: 90
        placeholderText: "Search"
        color: "#eff0f1"
        selectByMouse: true
        font.pixelSize: 12
    }
    Button {
        objectName: "historyClearFilter"
        text: "Clear"
        enabled: filter.filtered
        onClicked: filter.clear()
    }
}
