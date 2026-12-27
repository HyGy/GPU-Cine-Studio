import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// How a text over the picture looks: place, font, size, colour, background,
// with a sample. Used for the transcript on the monitors and for subtitles.
ColumnLayout {
    id: editor
    property var look: ({})
    property string prefix: "transcriptLook_"       // of the object names
    // live: a slider is still being moved, one with live = false follows
    signal change(var values, bool live)
    property color colorText: "#eff0f1"
    property color colorSubText: "#aaaaaa"
    spacing: 12

    component Name: Label { color: editor.colorText; font.pixelSize: 12 }
    component Percent: RowLayout {
        id: percent
        property string what: ""
        property alias from: slider.from
        property alias to: slider.to
        property alias stepSize: slider.stepSize
        spacing: 8
        function values() { var c = {}; c[what] = Math.round(slider.value * 10) / 10; return c }
        Slider {
            id: slider
            objectName: editor.prefix + percent.what
            Layout.preferredWidth: 220
            snapMode: Slider.SnapAlways
            value: editor.look[percent.what] || 0
            onMoved: editor.change(percent.values(), pressed)
            onPressedChanged: if (!pressed) editor.change(percent.values(), false)
        }
        Label { text: (editor.look[percent.what] || 0) + " %"; color: editor.colorSubText; font.pixelSize: 12 }
    }

    Rectangle {
        Layout.preferredWidth: 400; Layout.preferredHeight: 225
        gradient: Gradient { GradientStop { position: 0; color: "#5b7f9c" } GradientStop { position: 1; color: "#6d6a52" } }
        SubtitleItem { objectName: "transcriptSample"; anchors.fill: parent; look: editor.look; text: "This is how the text looks on the picture." }
    }
    GridLayout {
        columns: 2
        columnSpacing: 14; rowSpacing: 8
        Name { text: "Position" }
        ComboBox {
            objectName: editor.prefix + "place"
            readonly property var keys: ["top", "middle", "bottom"]
            Layout.preferredWidth: 220
            model: ["Top", "Middle", "Bottom"]
            currentIndex: keys.indexOf(editor.look.place)
            onActivated: editor.change({ place: keys[currentIndex] }, false)
        }
        Name { text: "Distance from the edge"; opacity: editor.look.place === "middle" ? 0.5 : 1 }
        Percent { what: "distance"; from: 0; to: 40; stepSize: 1; enabled: editor.look.place !== "middle" }
        Name { text: "Font" }
        RowLayout {
            spacing: 10
            ComboBox {
                objectName: editor.prefix + "font"
                readonly property var names: ["The program's font"].concat(Qt.fontFamilies())
                Layout.fillWidth: true
                Layout.minimumWidth: 100
                Layout.preferredWidth: 220
                Layout.maximumWidth: 220
                popup.height: 300
                model: names
                currentIndex: Math.max(0, names.indexOf(editor.look.font))
                onActivated: editor.change({ font: currentIndex === 0 ? "" : names[currentIndex] }, false)
            }
            CheckBox {
                id: boldBox
                objectName: editor.prefix + "bold"
                text: "Bold"
                checked: editor.look.bold === true
                onToggled: editor.change({ bold: checked }, false)
                contentItem: Label { text: boldBox.text; color: editor.colorText; font.pixelSize: 12; verticalAlignment: Text.AlignVCenter
                                     leftPadding: boldBox.indicator.width + boldBox.spacing }
            }
        }
        Name { text: "Size (of the picture's height)" }
        Percent { what: "size"; from: 2; to: 15; stepSize: 0.5 }
        Name { text: "Colour" }
        ComboBox {
            objectName: editor.prefix + "colour"
            readonly property var keys: ["#ffffff", "#ffe14a", "#7fe7ff", "#8dff8d"]
            Layout.preferredWidth: 220
            model: ["White", "Yellow", "Light blue", "Green"]
            currentIndex: Math.max(0, keys.indexOf(editor.look.colour))
            onActivated: editor.change({ colour: keys[currentIndex] }, false)
        }
        Name { text: "Dark background" }
        Percent { what: "background"; from: 0; to: 100; stepSize: 5 }
    }
}
