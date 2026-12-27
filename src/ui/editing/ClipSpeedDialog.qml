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
    // from the slider: whole percents, the usual speeds are easy to hit
    function setPercent(p) {
        var stops = [25, 50, 75, 100, 125, 150, 200, 300, 400, 500, 800]
        for (var i = 0; i < stops.length; i++)
            if (Math.abs(Math.log(p / stops[i])) < 0.025) p = stops[i]
        percent.text = String(Math.round(p))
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
            Layout.fillWidth: true
            spacing: 8
            // The middle is 100%, one end 10%, the other 1000%: halving and doubling are equally far.
            // It stops at the usual speeds; a double click goes back to 100%.
            Slider {
                id: slider
                objectName: "speedSlider"
                Layout.fillWidth: true
                focusPolicy: Qt.NoFocus
                from: -1
                to: 1
                Accessible.name: "Speed"
                onMoved: dialog.setPercent(Math.pow(10, value) * 100)
                Binding on value {
                    when: !slider.pressed
                    value: dialog.speed > 0 ? Math.max(-1, Math.min(1, Math.log(dialog.speed) / Math.LN10)) : 0
                    restoreMode: Binding.RestoreNone
                }
                TapHandler { onDoubleTapped: percent.text = "100" }
            }
            TextField {
                id: percent
                objectName: "speedPercent"
                Layout.preferredWidth: 70
                selectByMouse: true
                horizontalAlignment: Text.AlignRight
                validator: RegularExpressionValidator { regularExpression: /[0-9]{0,4}([.,][0-9]{0,3})?/ }
                Accessible.name: "Speed in percent"
            }
            Label { text: "%" }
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
