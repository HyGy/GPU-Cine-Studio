import QtQuick.Controls

// An entry of a bin row's menu that only a kept In-Out part has.
MenuItem {
    property bool part: false
    visible: part
    height: part ? implicitHeight : 0
}
