import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// Clip Speed...: how fast the media of the clips runs, in percent; the new length and
// what is in the way are shown before anything changes. A real top-level window (see
// TimelinePanel's splitBlockedWindow for why). Enter applies, Esc closes.
Window {
    id: dialog

    property var timeline: null
    property var clipIds: []
    property bool ripple: true
    readonly property real speed: parseFloat(String(percent.text).replace(",", ".")) / 100
    readonly property var plan: visible && timeline ? timeline.speedPlan(clipIds, speed, ripple) : null

    function present(ids) {
        clipIds = ids
        ripple = timeline.rippleEditEnabled
        percent.text = timeline.speedText(timeline.clipTiming(ids[0]).speed).replace("%", "")
        visible = true
        raise()
        requestActivate()
        percent.forceActiveFocus()
        percent.selectAll()
    }
    function apply() {
        if (!plan || !plan.ok) return
        visible = false
        timeline.setClipsSpeed(clipIds, speed, ripple)
    }

    title: "Clip Speed"
    modality: Qt.ApplicationModal
    flags: Qt.Dialog
    width: 400
    height: column.implicitHeight + 32
    visible: false
    color: palette.window

    Shortcut { sequences: ["Return", "Enter"]; enabled: dialog.visible; onActivated: dialog.apply() }
    Shortcut { sequences: [StandardKey.Cancel]; enabled: dialog.visible; onActivated: dialog.visible = false }

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        RowLayout {
            spacing: 8
            Label { text: "Speed" }
            TextField {
                id: percent
                objectName: "speedPercent"
                Layout.preferredWidth: 80
                selectByMouse: true
                horizontalAlignment: Text.AlignRight
                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,4}([.,][0-9]{0,3})?/ }
                Accessible.name: "Speed in percent"
            }
            Label { text: "%" }
        }
        RowLayout {
            spacing: 6
            Repeater {
                model: [25, 50, 100, 150, 200, 400]
                delegate: Button {
                    required property int modelData
                    objectName: "speedPreset_" + modelData
                    focusPolicy: Qt.NoFocus
                    Layout.preferredWidth: 54
                    text: modelData + "%"
                    highlighted: Math.abs(dialog.speed * 100 - modelData) < 1e-6
                    onClicked: percent.text = String(modelData)
                }
            }
        }
        CheckBox {
            objectName: "speedRipple"
            text: "Ripple: move the clips behind"
            checked: dialog.ripple
            onToggled: dialog.ripple = checked
        }
        Label {
            objectName: "speedResult"
            Layout.fillWidth: true
            Layout.preferredHeight: implicitHeight
            wrapMode: Text.WordWrap
            color: dialog.plan && !dialog.plan.ok ? "#ffcc66" : palette.windowText
            text: !dialog.plan ? "" : dialog.plan.ok ? dialog.plan.text : dialog.plan.reason
        }
        Row {
            Layout.alignment: Qt.AlignRight
            spacing: 8
            Button { focusPolicy: Qt.NoFocus; text: "Cancel"; onClicked: dialog.visible = false }
            Button {
                objectName: "speedApply"
                focusPolicy: Qt.NoFocus
                text: "Change"
                enabled: dialog.plan !== null && dialog.plan.ok
                highlighted: enabled
                onClicked: dialog.apply()
            }
        }
    }
}
