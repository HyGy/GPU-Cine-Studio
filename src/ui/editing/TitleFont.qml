import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0
import "../components"

// A title's font: family, style and size. What is pointed at is on the picture
// at once; it is only written into the title when it is taken.
ColumnLayout {
    id: root
    property var panel: null                // TitleInspectorPanel
    readonly property string description: panel ? panel.str("font-desc", "Sans Bold 36") : ""
    readonly property var font: TitleFonts.parse(description)
    spacing: 6

    function show(family, style, size) { var d = TitleFonts.describe(family, style, size); if (d !== "") panel.pushLive("font-desc", d) }
    function take(family, style, size) { var d = TitleFonts.describe(family, style, size); if (d !== "") panel.commit("font-desc", d, "Set title font") }
    function back() { panel.pushLive("font-desc", description) }

    Text { text: "Font"; color: "#cccccc"; font.pixelSize: 11 }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        LivePick {
            objectName: "titleFontFamily"
            Layout.fillWidth: true; Layout.preferredWidth: 200
            entries: TitleFonts.familiesFor(root.panel ? root.panel.str("text", "") : "")
            all: TitleFonts.families()
            allText: "Show all fonts, also those without the letters of this title"
            current: root.font.family
            searchable: true
            asFonts: true
            onPreviewed: function(f) { root.show(f, root.font.style, root.font.size) }
            onPicked: function(f) { root.take(f, root.font.style, root.font.size) }
            onCancelled: root.back()
        }
        LivePick {
            objectName: "titleFontStyle"
            Layout.fillWidth: true; Layout.preferredWidth: 110
            enabled: root.font.installed
            entries: TitleFonts.styles(root.font.family)
            current: root.font.style
            onPreviewed: function(s) { root.show(root.font.family, s, root.font.size) }
            onPicked: function(s) { root.take(root.font.family, s, root.font.size) }
            onCancelled: root.back()
        }
    }
    Text {
        objectName: "titleFontMissing"
        visible: !root.font.installed
        Layout.fillWidth: true
        wrapMode: Text.WordWrap
        text: "This font is not installed on this computer; another one is shown."
        color: "#f0c070"; font.pixelSize: 11
    }
    RowLayout {
        Layout.fillWidth: true
        spacing: 6
        enabled: root.font.installed
        Text { text: "Size"; color: "#cccccc"; font.pixelSize: 11; Layout.preferredWidth: 30 }
        Slider {
            id: slider
            objectName: "titleFontSize"
            Layout.fillWidth: true
            implicitHeight: 18
            focusPolicy: Qt.NoFocus
            from: 6; to: 200; stepSize: 1
            value: root.font.size
            onValueChanged: if (pressed || wheel.active) root.show(root.font.family, root.font.style, Math.round(value))
            function finish() {
                var v = Math.round(value)
                if (v !== root.font.size) root.take(root.font.family, root.font.style, v)
                value = Qt.binding(function() { return root.font.size })
            }
            onPressedChanged: if (!pressed) finish()
            WheelStep { id: wheel; onWheelFinished: slider.finish() }
            background: Rectangle {
                implicitWidth: 100; implicitHeight: 4
                x: slider.leftPadding; y: slider.topPadding + slider.availableHeight / 2 - 2
                width: slider.availableWidth; height: 4; radius: 2; color: "#3a3a3a"
                Rectangle { width: slider.visualPosition * parent.width; height: 4; radius: 2; color: "#3daee9" }
            }
            handle: Rectangle {
                implicitWidth: 14; implicitHeight: 14; radius: 7
                x: slider.leftPadding + slider.visualPosition * (slider.availableWidth - width)
                y: slider.topPadding + slider.availableHeight / 2 - height / 2
                color: slider.pressed ? "#5fc4f8" : "#3daee9"
            }
        }
        TextField {
            id: typed
            objectName: "titleFontSizeText"
            Layout.preferredWidth: 52
            implicitHeight: 24
            horizontalAlignment: TextInput.AlignRight
            font.pixelSize: 12
            validator: IntValidator { bottom: 1; top: 999 }
            property bool dropped: false
            text: Math.round(slider.pressed || wheel.active ? slider.value : root.font.size)
            function put(v) { text = String(v); root.show(root.font.family, root.font.style, v) }
            function rebind() { text = Qt.binding(function() { return String(Math.round(slider.pressed || wheel.active ? slider.value : root.font.size)) }) }
            onTextEdited: if (acceptableInput) root.show(root.font.family, root.font.style, Number(text))
            onEditingFinished: {
                if (dropped) return
                if (acceptableInput && Number(text) !== root.font.size) root.take(root.font.family, root.font.style, Number(text))
                rebind()
            }
            onAccepted: Backend.shortcuts.releaseTextFocus()
            Keys.onShortcutOverride: function(e) { e.accepted = [Qt.Key_Up, Qt.Key_Down, Qt.Key_Escape].indexOf(e.key) >= 0 }
            Keys.onUpPressed: put(Math.min(999, Number(text) + 1))
            Keys.onDownPressed: put(Math.max(1, Number(text) - 1))
            Keys.onEscapePressed: { dropped = true; root.back(); Backend.shortcuts.releaseTextFocus(); dropped = false; rebind() }
        }
    }
}
