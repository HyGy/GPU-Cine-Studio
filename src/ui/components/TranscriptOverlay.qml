import QtQuick
import VideoEditor 1.0

// What is said now, over a monitor's picture (this item = the picture). Only to
// read along: it is not part of the picture, stills and renders do not have it.
SubtitleItem {
    visible: text !== "" && width > 0
}
