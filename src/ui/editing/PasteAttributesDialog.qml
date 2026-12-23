import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// Paste Attributes...: which groups of the copied clip replace those of the
// selected clips. A real top-level window (see TimelinePanel's
// splitBlockedWindow for why). Enter applies, Esc closes.
Window {
    id: dialog

    property var clipboard: null
    property var available: ({})
    property var chosen: ({})
    readonly property var keys: clipboard ? clipboard.attributeGroups.map(function(g) { return g.key })
                                            .filter(function(k) { return available[k] === true && chosen[k] === true }) : []

    function present() {
        available = clipboard.availableGroups()
        chosen = ({})
        visible = true
        raise()
        requestActivate()
    }
    function apply() {
        if (keys.length) clipboard.pasteAttributes(keys)
        visible = false
    }

    title: "Paste Attributes"
    modality: Qt.ApplicationModal
    flags: Qt.Dialog
    width: 320
    height: column.implicitHeight + 32
    visible: false
    color: palette.window

    Shortcut { sequences: ["Return", "Enter"]; enabled: dialog.visible; onActivated: dialog.apply() }
    Shortcut { sequences: [StandardKey.Cancel]; enabled: dialog.visible; onActivated: dialog.visible = false }

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 16
        spacing: 8

        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: "Replace on the selected clips with the copied clip's:"
        }
        Repeater {
            model: dialog.clipboard ? dialog.clipboard.attributeGroups : []
            delegate: CheckBox {
                objectName: "pasteAttr_" + modelData.key
                text: modelData.label
                enabled: dialog.available[modelData.key] === true
                checked: dialog.chosen[modelData.key] === true
                onToggled: {
                    var c = Object.assign({}, dialog.chosen)
                    c[modelData.key] = checked
                    dialog.chosen = c
                }
            }
        }
        Row {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            Button { focusPolicy: Qt.NoFocus; text: "Cancel"; onClicked: dialog.visible = false }
            Button {
                objectName: "pasteAttrApply"
                focusPolicy: Qt.NoFocus
                text: "Paste"
                enabled: dialog.keys.length > 0
                highlighted: enabled
                onClicked: dialog.apply()
            }
        }
    }
}
