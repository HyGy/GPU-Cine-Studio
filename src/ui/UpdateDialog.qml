import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import VideoEditor 1.0

// Help > Check for Updates..., and the details behind the notice bar.
Window {
    id: dlg
    title: "Updates — GPU Cine Studio"
    width: 560
    height: 420
    minimumWidth: 440
    minimumHeight: 300
    visible: false
    modality: Qt.ApplicationModal
    flags: Qt.Dialog
    color: "#31363b"

    readonly property bool found: Updates.state === "available"

    function present(checkNow) {
        if (checkNow) Updates.check()
        x = Screen.virtualX + (Screen.width - width) / 2
        y = Screen.virtualY + (Screen.height - height) / 2
        show()
        raise()
    }

    // Esc = the Close button
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: dlg.visible
        onActivated: dlg.close()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 16
        spacing: 10

        Label {
            objectName: "updateHeadline"
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: "#eff0f1"
            font.pixelSize: 15
            font.bold: true
            text: dlg.found ? "A new version is available: " + Updates.version.replace(/^v/, "")
                : Updates.state === "checking" ? "Checking for a new version..."
                : Updates.state === "current" ? "You have the newest version."
                : Updates.state === "failed" ? "Could not check for a new version. Is there an internet connection?"
                : "Not checked yet."
        }
        Label {
            color: "#a0a4a8"
            font.pixelSize: 12
            text: "This version: " + Backend.appVersion
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: dlg.found
            color: "#232629"
            border.color: "#5d6066"
            ScrollView {
                anchors.fill: parent
                anchors.margins: 1
                TextArea {
                    objectName: "updateNotes"
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    // never rich text: it could load pictures from anywhere
                    textFormat: TextEdit.PlainText
                    color: "#eff0f1"
                    font.pixelSize: 12
                    text: Updates.notes !== "" ? Updates.notes : "No release notes."
                    background: null
                }
            }
        }
        TextEdit {
            Layout.fillWidth: true
            visible: dlg.found
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.WrapAnywhere
            textFormat: TextEdit.PlainText
            color: "#3daee9"
            font.pixelSize: 12
            text: Updates.pageUrl
        }
        Item { Layout.fillHeight: true; visible: !dlg.found }

        CheckBox {
            id: autoCheck
            objectName: "updateAutoCheck"
            text: "Look for a new version at the start (once a day)"
            checked: Updates.enabled
            onToggled: { Updates.enabled = checked; checked = Qt.binding(function() { return Updates.enabled }) }
            contentItem: Label {
                text: autoCheck.text
                color: "#eff0f1"
                font.pixelSize: 12
                verticalAlignment: Text.AlignVCenter
                leftPadding: autoCheck.indicator.width + autoCheck.spacing
            }
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            color: "#a0a4a8"
            font.pixelSize: 11
            text: "Only the public list of releases on GitHub is read. Nothing about you or your projects is sent, and nothing is downloaded or installed by itself."
        }

        // (plain anchors: a RowLayout loses a button that turns visible here)
        Item {
            Layout.fillWidth: true
            Layout.preferredHeight: closeButton.implicitHeight
            Button {
                objectName: "updateSkip"
                anchors.left: parent.left
                visible: dlg.found
                text: "Skip This Version"
                onClicked: { Updates.skip(); dlg.close() }
            }
            Row {
                anchors.right: parent.right
                spacing: 8
                Button {
                    objectName: "updateOpenPage"
                    visible: dlg.found
                    text: "Open Download Page"
                    onClicked: Qt.openUrlExternally(Updates.pageUrl)
                }
                Button {
                    visible: !dlg.found
                    enabled: Updates.state !== "checking"
                    text: "Check Again"
                    onClicked: Updates.check()
                }
                Button {
                    id: closeButton
                    objectName: "updateClose"
                    text: "Close"
                    onClicked: dlg.close()
                }
            }
        }
    }
}
