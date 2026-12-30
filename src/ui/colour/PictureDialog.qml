import QtQuick
import QtQuick.Dialogs

FileDialog {
    signal picked(string path)
    title: "Choose a picture"
    nameFilters: ["Pictures (*.png *.jpg *.jpeg *.webp *.bmp *.tif *.tiff *.gif *.svg *.tga)", "All files (*)"]
    onAccepted: picked(decodeURIComponent(selectedFile.toString().replace("file://", "")))
}
