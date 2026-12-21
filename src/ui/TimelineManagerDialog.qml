import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// Manage Timelines: list of the project's timelines (name, clip count, active
// marker, resolution/fps) with New / Duplicate / Rename / Delete / Switch.
// All operations go through the TimelineStore. Resolution/fps are shown but
// NOT applied (per-timeline canvas applies in a later version).
Window {
    id: timelineManagerDialog
    objectName: "timelineManagerDialog"
    title: "Manage Timelines"
    width: 600
    height: 480
    visible: false
    modality: Qt.ApplicationModal
    flags: Qt.Dialog | Qt.WindowStaysOnTopHint
    color: colorBackground

    property var store: null
    property var loadingDialog: null
    property string selectedId: ""
    property bool renaming: false
    property string renameText: ""
    property string pendingDeleteId: ""

    readonly property color colorBackground: "#31363b"
    readonly property color colorPanel: "#232629"
    readonly property color colorText: "#eff0f1"
    readonly property color colorHighlight: "#3daee9"
    readonly property color colorBorder: "#5d6066"
    readonly property color colorSubText: "#aaaaaa"

    function listData() {
        var s = store
        if (!s) return []
        s.revision
        return s.peekItems()
    }

    function refresh() {
        var s = store
        if (s) s.captureActive()
        if (s && (selectedId === "" || s.order.indexOf(selectedId) < 0))
            selectedId = s.activeId
        if (renaming && s && s.order.indexOf(selectedId) < 0)
            renaming = false
    }

    function show() {
        refresh()
        renaming = false
        visible = true
        raise()
        requestActivate()
    }

    function requestRename(id) {
        show()
        if (store && id !== "" && store.order.indexOf(id) >= 0) {
            selectedId = id
            renaming = true
            renameText = store.items.get(id).name
            renameBarField.forceActiveFocus()
            renameBarField.selectAll()
        }
    }

    function requestDelete(id) {
        show()
        if (store && id !== "" && store.order.indexOf(id) >= 0) {
            selectedId = id
            pendingDeleteId = id
            confirmDeleteDialog.open()
        }
    }

    function commitRename() {
        if (store && selectedId !== "") {
            var r = store.rename(selectedId, renameText)
            if (!r.ok) console.warn("Timeline rename failed:", r.message)
        }
        renaming = false
    }

    function doNew() { if (store) { var r = store.create("", ""); if (r.ok) selectedId = r.id } refresh(); renaming = false }
    function doDuplicate() { if (store && selectedId !== "") { var r = store.duplicate(selectedId, ""); if (r.ok) selectedId = r.id } refresh(); renaming = false }
    // The main window does the switch (with its small "Switching to..." notice).
    signal switchRequested(string id)
    function doSwitch(id) { if (store) { switchRequested(id); selectedId = id } refresh(); renaming = false }
    function doDelete() {
        if (!store || pendingDeleteId === "") return
        store.remove(pendingDeleteId)
        pendingDeleteId = ""
        refresh()
        renaming = false
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 58
            color: colorPanel
            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 15
                spacing: 4
                Text {
                    text: "Manage Timelines"
                    font.pixelSize: 17
                    font.bold: true
                    color: colorText
                }
                Text {
                    text: "Resolution and frame rate are shown but apply in a later version."
                    font.pixelSize: 11
                    color: colorSubText
                }
            }
        }

        Rectangle { Layout.fillWidth: true; height: 2; color: colorHighlight }

        // List
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: colorBackground

            ListView {
                id: listView
                anchors.fill: parent
                anchors.margins: 12
                clip: true
                spacing: 4
                model: listData()

                delegate: Rectangle {
                    id: row
                    width: listView.width
                    height: 52
                    radius: 4
                    color: modelData.active ? "#2c3e50" : (modelData.id === selectedId ? "#3a3f45" : colorPanel)
                    border.color: modelData.id === selectedId ? colorHighlight : colorBorder
                    border.width: modelData.id === selectedId ? 1 : 0

                    MouseArea {
                        anchors.fill: parent
                        onClicked: { selectedId = modelData.id; renaming = false }
                        onDoubleClicked: doSwitch(modelData.id)
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 10

                        Text {
                            text: modelData.active ? "●" : ""
                            color: colorHighlight
                            font.pixelSize: 12
                            Layout.preferredWidth: 16
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                text: modelData.name
                                color: colorText
                                font.pixelSize: 13
                                font.bold: modelData.active
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Text {
                                text: (modelData.clipCount || 0) + (modelData.clipCount === 1 ? " clip" : " clips")
                                      + " · " + (modelData.settings.width || "auto") + "×"
                                      + (modelData.settings.height || "auto") + " @ "
                                      + (modelData.settings.fps || "auto") + " fps"
                                color: colorSubText
                                font.pixelSize: 11
                            }
                        }
                    }
                }
            }
        }

        // Rename bar (shown while renaming)
        Rectangle {
            visible: renaming
            Layout.fillWidth: true
            Layout.preferredHeight: 48
            color: colorPanel
            RowLayout {
                anchors.fill: parent
                anchors.margins: 10
                spacing: 8
                Label { text: "Rename:"; color: colorText }
                TextField {
                    id: renameBarField
                    objectName: "renameBarField"
                    Layout.fillWidth: true
                    text: renameText
                    onTextChanged: renameText = text
                    onAccepted: commitRename()
                }
                Button { text: "OK"; onClicked: commitRename() }
                Button { text: "Cancel"; onClicked: renaming = false }
            }
        }

        // Footer
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 56
            color: colorPanel
            RowLayout {
                anchors.fill: parent
                anchors.margins: 10
                spacing: 8

                Button { text: "New"; onClicked: doNew() }
                Button { text: "Duplicate"; enabled: selectedId !== ""; onClicked: doDuplicate() }
                Button { text: "Rename"; enabled: selectedId !== ""; onClicked: {
                    if (store && selectedId !== "") { renaming = true; renameText = store.items.get(selectedId).name; renameBarField.forceActiveFocus() }
                } }
                Button { text: "Delete"; enabled: selectedId !== ""; onClicked: requestDelete(selectedId) }

                Item { Layout.fillWidth: true }

                Button {
                    text: "Switch"
                    enabled: selectedId !== "" && (!store || selectedId !== store.activeId)
                    onClicked: doSwitch(selectedId)
                }
                Button { text: "Close"; onClicked: timelineManagerDialog.close() }
            }
        }
    }

    Dialog {
        id: confirmDeleteDialog
        objectName: "confirmDeleteTimelineDialog"
        anchors.centerIn: parent
        modal: true
        title: "Delete Timeline"
        width: 420
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

        ColumnLayout {
            width: parent.width
            spacing: 12
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: colorText
                text: {
                    var nm = ""
                    if (store && pendingDeleteId !== "" && store.items.has(pendingDeleteId))
                        nm = store.items.get(pendingDeleteId).name
                    return store && store.order.length <= 1
                           ? "Cannot delete the last timeline."
                           : "Delete timeline \"" + nm + "\"? This cannot be undone."
                }
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                Button { text: "Cancel"; onClicked: confirmDeleteDialog.close() }
                Button {
                    text: "Delete"
                    enabled: store && store.order.length > 1
                    onClicked: { doDelete(); confirmDeleteDialog.close() }
                }
            }
        }
    }
}
