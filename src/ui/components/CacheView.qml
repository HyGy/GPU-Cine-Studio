import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// What takes how much room on the disk, by kind with sub kinds, and an Empty
// button on each: Project Settings > Cache (the project's own) and Settings >
// Cache (what all projects share).
// usage: [{kind, label, path, bytes, files, deletable, busy, children: [{key, label, bytes, files, detail, busy}]}]
// path: where it is (a folder or a file).
Item {
    id: cacheTab
    property var usage: []
    property bool scanning: false
    property double freeBytes: 0
    property string folder: ""
    property string heading: ""
    property string emptyText: ""           // without anything to show
    property var expanded: ({})
    property color colorBackground: "#31363b"
    property color colorPanel: "#232629"
    property color colorText: "#eff0f1"
    property color colorDisabled: "#7a7c7f"
    property color colorHighlight: "#3daee9"
    property color colorBorder: "#5d6066"
    signal refreshRequested()
    signal emptyRequested(string kind, string key)
    readonly property double totalBytes: {
        var t = 0
        for (var i = 0; i < usage.length; i++) t += usage[i].bytes
        return t
    }
    // A folder is opened; of a file the folder it is in.
    function openPath(path) {
        var file = /\.[A-Za-z0-9]+$/.test(path) && !/\/\.[^\/]*$/.test(path)
        Qt.openUrlExternally("file://" + (file ? path.slice(0, path.lastIndexOf("/")) : path).split("/").map(encodeURIComponent).join("/"))
    }
    property var kindColor: function(kind) { return "#9a7bd6" }
    property var subLabel: function(kind, c) { return c.label }
    property var subActive: function(kind, c) { return false }
    property var consequence: function(kind, key, active) { return "" }      // the sentence after "The files are deleted; "

    function bytesText(b) {
        if (!(b > 0)) return "0 B"
        if (b < 1000) return Math.round(b) + " B"
        if (b < 1e6) return (b / 1e3).toFixed(1) + " KB"
        if (b < 1e9) return (b / 1e6).toFixed(1) + " MB"
        return (b / 1e9).toFixed(1) + " GB"
    }
    function countText(n) {
        var s = String(Math.round(n))
        var out = ""
        for (var i = 0; i < s.length; i++) {
            if (i > 0 && (s.length - i) % 3 === 0) out += "\u2009"
            out += s.charAt(i)
        }
        return out + (Math.round(n) === 1 ? " file" : " files")
    }
    function ask(kind, key, title, bytes, active) {
        confirmPopup.kind = kind
        confirmPopup.key = key
        confirmPopup.title = title
        confirmPopup.bytes = bytes
        confirmPopup.active = active
        confirmPopup.open()
    }

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        clip: true
        ColumnLayout {
            width: parent.width - 12
            spacing: 10

            // ---- the whole cache: total on top, the kinds below ----
            Rectangle {
                objectName: "cacheCard"
                Layout.fillWidth: true
                implicitHeight: headerCol.implicitHeight + 28
                radius: 8
                color: colorPanel
                border.color: colorBorder
                border.width: 1
                ColumnLayout {
                    id: headerCol
                    anchors.fill: parent
                    anchors.margins: 14
                    spacing: 8
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        Label { text: cacheTab.heading; color: colorDisabled; font.pixelSize: 12 }
                        Label {
                            text: cacheTab.folder
                            Layout.fillWidth: true
                            Layout.minimumWidth: 40
                            horizontalAlignment: Text.AlignRight
                            color: colorDisabled
                            font.pixelSize: 11
                            font.family: "Monospace"
                            elide: Text.ElideMiddle
                        }
                        Button {
                            objectName: "cacheOpenFolder"
                            text: "Open folder"
                            enabled: cacheTab.folder !== ""
                            onClicked: Qt.openUrlExternally("file://" + cacheTab.folder)
                        }
                        ToolButton {
                            id: cacheRefreshButton
                            objectName: "cacheRefresh"
                            Accessible.name: "Refresh cache sizes"
                            onClicked: cacheTab.refreshRequested()
                            contentItem: Text {
                                text: "\u27f3"
                                color: colorText
                                font.pixelSize: 18
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                RotationAnimator on rotation {
                                    running: cacheTab.scanning
                                    from: 0; to: 360; duration: 900; loops: Animation.Infinite
                                }
                            }
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            objectName: "cacheTotal"
                            Layout.alignment: Qt.AlignVCenter
                            text: cacheTab.bytesText(cacheTab.totalBytes)
                            color: colorText
                            font.pixelSize: 30
                            font.bold: true
                        }
                        Label {
                            objectName: "cacheFree"
                            Layout.fillWidth: true
                            Layout.alignment: Qt.AlignVCenter
                            horizontalAlignment: Text.AlignRight
                            text: "Free on disk: " + (cacheTab.freeBytes > 0 ? cacheTab.bytesText(cacheTab.freeBytes) : "\u2014")
                            color: colorDisabled
                            font.pixelSize: 12
                        }
                    }
                    // stacked usage bar
                    Rectangle {
                        Layout.fillWidth: true
                        height: 8
                        radius: 4
                        color: "#3a3f47"
                        clip: true
                        Row {
                            anchors.fill: parent
                            Repeater {
                                model: cacheTab.usage
                                Rectangle {
                                    height: parent.height
                                    width: cacheTab.totalBytes > 0 ? parent.width * modelData.bytes / cacheTab.totalBytes : 0
                                    color: cacheTab.kindColor(modelData.kind)
                                }
                            }
                        }
                    }
                    // legend
                    Flow {
                        Layout.fillWidth: true
                        spacing: 16
                        Repeater {
                            model: cacheTab.usage
                            Row {
                                spacing: 5
                                Rectangle { width: 8; height: 8; radius: 4; color: cacheTab.kindColor(modelData.kind); anchors.verticalCenter: parent.verticalCenter }
                                Label { text: modelData.label + "  " + cacheTab.bytesText(modelData.bytes); color: colorDisabled; font.pixelSize: 11 }
                            }
                        }
                    }
                    // ---- the kinds: parts of the total above, so inside its card ----
                    Repeater {
                        model: cacheTab.usage
                        Rectangle {
                            id: kindCard
                            required property var modelData
                            readonly property string kind: modelData.kind
                            readonly property var kids: modelData.children
                            readonly property bool open: kids.length > 0 && cacheTab.expanded[kind] === true
                            objectName: "cacheKind_" + kind
                            Layout.fillWidth: true
                            implicitHeight: kindCol.implicitHeight + 20
                            radius: 6
                            color: colorBackground
                            border.color: colorBorder
                            border.width: 1
                            property double bytes: modelData.bytes
                            property double files: modelData.files

                            ColumnLayout {
                                id: kindCol
                                anchors.fill: parent
                                anchors.margins: 10
                                spacing: 6
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Rectangle { width: 10; height: 10; radius: 5; color: cacheTab.kindColor(kindCard.kind) }
                                    Label {
                                        text: kindCard.kids.length > 0 ? (kindCard.open ? "\u25be" : "\u25b8") : ""
                                        color: colorDisabled
                                        Layout.preferredWidth: 12
                                    }
                                    Label {
                                        text: modelData.label
                                        color: colorText
                                        font.pixelSize: 14
                                        font.bold: true
                                    }
                                    Loader {   // destroyed when idle, see LoadingDialog.qml
                                        active: modelData.busy
                                        visible: active
                                        sourceComponent: BusyIndicator { implicitWidth: 16; implicitHeight: 16 }
                                    }
                                    Label { visible: modelData.busy; text: "generating\u2026"; color: colorDisabled; font.pixelSize: 11 }
                                    Item { Layout.fillWidth: true }
                                    Label { text: cacheTab.countText(modelData.files); color: colorDisabled; font.pixelSize: 11 }
                                    Label {
                                        text: cacheTab.bytesText(modelData.bytes)
                                        color: colorText
                                        font.pixelSize: 14
                                        Layout.preferredWidth: 80
                                        horizontalAlignment: Text.AlignRight
                                    }
                                    Button {
                                        objectName: "cacheKindEmpty_" + kindCard.kind
                                        visible: modelData.deletable
                                        text: "\ud83d\uddd1 Empty"
                                        enabled: modelData.bytes > 0 || modelData.files > 0
                                        Accessible.name: "Empty " + modelData.label
                                        onClicked: {
                                            var act = false
                                            for (var i = 0; i < kindCard.kids.length; i++) if (cacheTab.subActive(kindCard.kind, kindCard.kids[i])) act = true
                                            cacheTab.ask(kindCard.kind, "", modelData.label, modelData.bytes, act)
                                        }
                                        contentItem: Text {
                                            text: parent.text
                                            color: parent.enabled ? (parent.hovered ? "#ff7b72" : colorText) : colorDisabled
                                            horizontalAlignment: Text.AlignHCenter
                                            verticalAlignment: Text.AlignVCenter
                                        }
                                        background: Rectangle {
                                            radius: 4
                                            color: parent.hovered && parent.enabled ? "#3d2528" : "transparent"
                                            border.color: parent.hovered && parent.enabled ? "#ff7b72" : colorBorder
                                        }
                                    }
                                }
                                // where it is
                                Label {
                                    id: where
                                    objectName: "cachePath_" + kindCard.kind
                                    visible: text !== ""
                                    Layout.fillWidth: true
                                    Layout.leftMargin: 24
                                    text: kindCard.modelData.path || ""
                                    elide: Text.ElideMiddle
                                    color: whereMouse.containsMouse ? colorHighlight : colorDisabled
                                    font.pixelSize: 10
                                    font.family: "Monospace"
                                    MouseArea {
                                        id: whereMouse
                                        width: Math.min(parent.width, parent.implicitWidth); height: parent.height
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: cacheTab.openPath(where.text)
                                    }
                                    ToolTip.visible: whereMouse.containsMouse; ToolTip.delay: 500; ToolTip.text: "Open the folder: " + text
                                }
                                // share bar
                                Rectangle {
                                    Layout.fillWidth: true
                                    height: 3
                                    radius: 1.5
                                    color: "#3a3f47"
                                    Rectangle {
                                        height: parent.height
                                        radius: 1.5
                                        width: cacheTab.totalBytes > 0 ? parent.width * modelData.bytes / cacheTab.totalBytes : 0
                                        color: cacheTab.kindColor(kindCard.kind)
                                    }
                                }
                                // sub rows
                                Repeater {
                                    model: kindCard.open ? kindCard.kids : []
                                    RowLayout {
                                        id: subRow
                                        required property var modelData
                                        objectName: "cacheSub_" + kindCard.kind + "_" + modelData.key
                                        Layout.fillWidth: true
                                        Layout.leftMargin: 24
                                        spacing: 8
                                        Label {
                                            text: cacheTab.subLabel(kindCard.kind, modelData)
                                            color: colorText
                                            font.pixelSize: 12
                                        }
                                        Label {
                                            text: modelData.detail
                                            visible: text !== ""
                                            color: colorDisabled
                                            font.pixelSize: 11
                                        }
                                        Label {
                                            visible: cacheTab.subActive(kindCard.kind, modelData)
                                            text: "active"
                                            color: colorHighlight
                                            font.pixelSize: 11
                                        }
                                        Loader {   // destroyed when idle, see LoadingDialog.qml
                                            active: !!modelData.busy
                                            visible: active
                                            sourceComponent: BusyIndicator { implicitWidth: 14; implicitHeight: 14 }
                                        }
                                        Item { Layout.fillWidth: true }
                                        Label { text: cacheTab.countText(modelData.files); color: colorDisabled; font.pixelSize: 11 }
                                        Label {
                                            text: cacheTab.bytesText(modelData.bytes)
                                            color: colorText
                                            font.pixelSize: 12
                                            Layout.preferredWidth: 80
                                            horizontalAlignment: Text.AlignRight
                                        }
                                        Button {
                                            objectName: "cacheSubEmpty_" + kindCard.kind + "_" + subRow.modelData.key
                                            visible: subRow.modelData.deletable !== false
                                            text: "\ud83d\uddd1 Empty"
                                            enabled: subRow.modelData.bytes > 0 || subRow.modelData.files > 0
                                            Accessible.name: "Empty " + cacheTab.subLabel(kindCard.kind, subRow.modelData)
                                            onClicked: cacheTab.ask(kindCard.kind, subRow.modelData.key,
                                                                    kindCard.modelData.label + " \u00b7 " + cacheTab.subLabel(kindCard.kind, subRow.modelData),
                                                                    subRow.modelData.bytes, cacheTab.subActive(kindCard.kind, subRow.modelData))
                                            contentItem: Text {
                                                text: parent.text
                                                color: parent.enabled ? (parent.hovered ? "#ff7b72" : colorText) : colorDisabled
                                                font.pixelSize: 11
                                                horizontalAlignment: Text.AlignHCenter
                                                verticalAlignment: Text.AlignVCenter
                                            }
                                            background: Rectangle {
                                                radius: 4
                                                color: parent.hovered && parent.enabled ? "#3d2528" : "transparent"
                                                border.color: parent.hovered && parent.enabled ? "#ff7b72" : colorBorder
                                            }
                                        }
                                    }
                                }
                            }
                            // click on the card header toggles the sub rows
                            MouseArea {
                                objectName: "cacheToggle_" + kindCard.kind
                                x: 0; y: 0
                                width: kindCard.width - 190
                                height: 36
                                enabled: kindCard.kids.length > 0
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var e = Object.assign({}, cacheTab.expanded)
                                    e[kindCard.kind] = !(e[kindCard.kind] === true)
                                    cacheTab.expanded = e
                                }
                            }
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: cacheTab.usage.length === 0
                text: cacheTab.emptyText
                color: colorDisabled
                font.pixelSize: 12
            }
            Item { Layout.preferredHeight: 6 }
        }
    }

    Popup {
        id: confirmPopup
        objectName: "cacheConfirm"
        modal: true
        anchors.centerIn: parent
        width: 440
        padding: 16
        closePolicy: Popup.CloseOnEscape
        property string kind: ""
        property string key: ""
        property string title: ""
        property double bytes: 0
        property bool active: false
        background: Rectangle { color: colorBackground; radius: 8; border.color: colorBorder }
        contentItem: ColumnLayout {
            spacing: 14
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                color: colorText
                text: "Empty " + confirmPopup.title + " (" + cacheTab.bytesText(confirmPopup.bytes) + ")? The files are deleted; "
                          + cacheTab.consequence(confirmPopup.kind, confirmPopup.key, confirmPopup.active)
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 10
                Button { text: "Cancel"; objectName: "cacheConfirmCancel"; onClicked: confirmPopup.close() }
                Button {
                    text: "Empty"
                    objectName: "cacheConfirmOk"
                    highlighted: true
                    onClicked: {
                        confirmPopup.close()
                        cacheTab.emptyRequested(confirmPopup.kind, confirmPopup.key)
                    }
                }
            }
        }
    }
}
