import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import VideoEditor 1.0

// A date (YYYY-MM-DD, "" = no limit): typed, or picked from the calendar button.
RowLayout {
    id: field
    property string placeholder: ""
    property alias text: input.text
    // The day as "yyyy-MM-dd", "" while empty or not a real date.
    readonly property string value: {
        var m = /^(\d{4})-(\d{1,2})-(\d{1,2})$/.exec(input.text.trim())
        if (!m) return ""
        var d = new Date(+m[1], +m[2] - 1, +m[3])
        return d.getMonth() === +m[2] - 1 ? Qt.formatDate(d, "yyyy-MM-dd") : ""
    }
    spacing: 2

    TextField {
        id: input
        Layout.preferredWidth: 100
        placeholderText: field.placeholder
        color: text.trim() !== "" && field.value === "" ? "#ff7b72" : "#eff0f1"
        selectByMouse: true
        font.pixelSize: 12
    }
    ToolButton {
        id: button
        text: "\u25be"
        Accessible.name: "Pick a date"
        onClicked: {
            var d = field.value !== "" ? new Date(field.value + "T12:00:00") : new Date()
            grid.year = d.getFullYear()
            grid.month = d.getMonth()
            popup.open()
        }
    }
    Popup {
        id: popup
        y: field.height + 2
        padding: 8
        background: Rectangle { color: "#31363b"; border.color: "#5d6066"; radius: 4 }
        contentItem: ColumnLayout {
            spacing: 4
            RowLayout {
                Layout.fillWidth: true
                ToolButton {
                    text: "\u2039"
                    Accessible.name: "Previous month"
                    onClicked: { if (grid.month === 0) { grid.month = 11; grid.year-- } else grid.month-- }
                }
                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    color: "#eff0f1"
                    font.bold: true
                    text: Qt.formatDate(new Date(grid.year, grid.month, 1), "yyyy-MM")
                }
                ToolButton {
                    text: "\u203a"
                    Accessible.name: "Next month"
                    onClicked: { if (grid.month === 11) { grid.month = 0; grid.year++ } else grid.month++ }
                }
            }
            MonthGrid {
                id: grid
                locale: Qt.locale("en_GB")      // weeks start on Monday
                delegate: Label {
                    required property var model
                    readonly property string day: model.year + "-" + String(model.month + 1).padStart(2, "0") + "-" + String(model.day).padStart(2, "0")
                    text: model.day
                    opacity: model.month === grid.month ? 1 : 0.35
                    color: day === field.value ? "#3daee9" : "#eff0f1"
                    font.bold: model.today || day === field.value
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    padding: 5
                    MouseArea { anchors.fill: parent; onClicked: { input.text = parent.day; popup.close() } }
                }
            }
        }
    }
}
