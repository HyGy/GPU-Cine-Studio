import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import VideoEditor 1.0
import "TitleSpans.js" as Spans

// A title's text with its formatted words, and how its lines are aligned. The
// buttons act on the selected part, on the whole text when nothing is selected.
ColumnLayout {
    id: root
    property var panel: null                // TitleInspectorPanel
    readonly property string stored: panel ? panel.str("text", "") : ""
    readonly property var storedSpans: panel && panel.params.spans ? panel.params.spans : []
    property var spans: []                  // of what is in the field now
    property string was: ""                 // ... and its text
    readonly property var font: TitleFonts.parse(panel ? panel.str("font-desc", "Sans Bold 36") : "")
    readonly property int from: area.selectionStart === area.selectionEnd ? 0 : area.selectionStart
    readonly property int to: area.selectionStart === area.selectionEnd ? area.length : area.selectionEnd
    spacing: 6

    onStoredChanged: load()
    onStoredSpansChanged: load()
    Component.onCompleted: load()
    function load() { was = area.text; if (area.text === stored) spans = storedSpans }
    function has(prop) { return Spans.all(spans, area.length, from, to, prop, prop === "b" ? font.bold : prop === "i" ? font.italic : false) }
    function styled(prop, value, label) {
        if (area.length > 0) keep(Spans.put(spans, area.length, from, to, prop, value), label)
    }
    function toggle(prop, label) { styled(prop, !has(prop), label) }
    function keep(s, label) {
        spans = s
        panel.commitAll({ text: area.text, spans: s.length ? s : undefined }, label)
        panel.pushLive("text", JSON.stringify({ text: area.text, spans: s }))
        area.forceActiveFocus()             // (the click on the button took it)
    }

    component Tool: Button {
        id: tool
        property string tip: ""
        property bool on: false
        implicitWidth: 26; implicitHeight: 24
        padding: 0
        focusPolicy: Qt.NoFocus             // (the selection stays)
        font.pixelSize: 13
        contentItem: Text { text: tool.text; font: tool.font; color: "white"; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
        background: Rectangle { radius: 3; color: tool.on ? "#2f5d8c" : tool.hovered ? "#3c4247" : "#26292c"; border.color: tool.on ? "#4a9eff" : "#3a3a3a" }
        ToolTip.visible: hovered; ToolTip.delay: 500; ToolTip.text: tip
    }
    component Align: Tool {
        id: align
        property string side: "center"
        on: root.panel && root.panel.str("line-alignment", "center") === side
        tip: "Lines of the text: " + side
        onClicked: root.panel.commit("line-alignment", side, "Align title lines")
        contentItem: Item {
            Repeater {
                model: [14, 9, 12]
                Rectangle {
                    required property int index
                    required property int modelData
                    width: modelData; height: 2; color: "white"
                    y: 6 + index * 4
                    x: align.side === "left" ? 6 : align.side === "right" ? 20 - width : 13 - width / 2
                }
            }
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 3
        Tool { objectName: "titleBold"; text: "B"; font.bold: true; on: root.has("b"); tip: "Bold (Ctrl+B): the selected words, or all"; onClicked: root.toggle("b", "Title bold") }
        Tool { objectName: "titleItalic"; text: "I"; font.italic: true; on: root.has("i"); tip: "Italic (Ctrl+I)"; onClicked: root.toggle("i", "Title italic") }
        Tool { objectName: "titleUnderline"; text: "U"; font.underline: true; on: root.has("u"); tip: "Underline (Ctrl+U)"; onClicked: root.toggle("u", "Title underline") }
        Tool {
            objectName: "titleWordColour"; text: "A"; tip: "Colour of the selected words"
            onClicked: { picker.from = root.from; picker.to = root.to; picker.open() }
            Rectangle { anchors { bottom: parent.bottom; bottomMargin: 3; horizontalCenter: parent.horizontalCenter } width: 14; height: 3; color: picker.selectedColor }
        }
        Tool {
            objectName: "titleClearFormat"; text: "\u2715"; font.pixelSize: 11; enabled: root.spans.length > 0; opacity: enabled ? 1 : 0.4
            tip: "Clear the formatting of the selected words, or of all"
            onClicked: { var s = root.spans; ["b", "i", "u", "color"].forEach(function(p) { s = Spans.put(s, area.length, root.from, root.to, p, undefined) }); root.keep(s, "Clear title formatting") }
        }
        Item { Layout.fillWidth: true }
        Align { objectName: "titleAlignLeft"; side: "left" }
        Align { objectName: "titleAlignCenter"; side: "center" }
        Align { objectName: "titleAlignRight"; side: "right" }
    }
    ColorDialog {
        id: picker
        property int from: 0
        property int to: 0
        selectedColor: "#ffd24a"
        onAccepted: root.keep(Spans.put(root.spans, area.length, from, Math.min(to, area.length), "color", String(Qt.rgba(selectedColor.r, selectedColor.g, selectedColor.b, 1))), "Title word colour")
    }
    Rectangle {
        Layout.fillWidth: true
        Layout.preferredHeight: 80
        color: "#1e1e1e"; border.color: "#3a3a3a"
        ScrollView {
            anchors { fill: parent; margins: 2 }
            clip: true
            TextArea {
                id: area
                objectName: "titleTextArea"
                color: "white"
                textFormat: TextEdit.PlainText
                wrapMode: TextArea.Wrap
                selectByMouse: true
                persistentSelection: true
                horizontalAlignment: { var a = root.panel ? root.panel.str("line-alignment", "center") : ""; return a === "left" ? TextEdit.AlignLeft : a === "right" ? TextEdit.AlignRight : TextEdit.AlignHCenter }
                text: root.stored
                onTextChanged: {
                    if (text === root.was) return       // (only the look: TitleHighlighter)
                    if (text === root.stored) { root.load(); return }
                    var before = root.was
                    root.was = text                     // (first: showing the look says "text changed" again)
                    root.spans = Spans.edited(root.spans, before, text, cursorPosition)
                    if (activeFocus) root.panel.pushLive("text", JSON.stringify({ text: text, spans: root.spans }))
                }
                onEditingFinished: root.panel.commitAll({ text: text, spans: root.spans.length ? root.spans : undefined }, "Set title text")
                // Enter is a new line here; Esc ends editing (commits).
                Keys.onEscapePressed: Backend.shortcuts.releaseTextFocus()
                // Undo with nothing left to write: the program's (a style is no step of the field).
                function undoKey(e) {
                    if (e.key !== Qt.Key_Z || text !== root.stored || !root.panel.clipMode) return ""
                    return e.modifiers === Qt.ControlModifier ? "undo" : e.modifiers === (Qt.ControlModifier | Qt.ShiftModifier) ? "redo" : ""
                }
                function styleKey(e) { return e.modifiers === Qt.ControlModifier ? { [Qt.Key_B]: "b", [Qt.Key_I]: "i", [Qt.Key_U]: "u" }[e.key] : undefined }
                Keys.onShortcutOverride: function(e) { e.accepted = styleKey(e) !== undefined || undoKey(e) !== "" }
                Keys.onPressed: function(e) {
                    var k = styleKey(e), u = undoKey(e)
                    if (u !== "") { e.accepted = true; root.panel.timelinePanel[u](); return }
                    if (k === undefined) return
                    e.accepted = true
                    root.toggle(k, { b: "Title bold", i: "Title italic", u: "Title underline" }[k])
                }
                TitleHighlighter { field: area.textDocument; spans: root.spans; bold: root.font.bold === true; italic: root.font.italic === true }
            }
        }
    }
}
