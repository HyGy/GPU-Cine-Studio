#pragma once
#include <gst/gst.h>

// The picture right after a seek is the one that playing shows at that time.
//
// A clip's videorate shows at every output time the picture of the file that is nearest to it. After
// a seek it cannot do that for the first one: the decoder cuts the picture at the seek position, which
// then seems to begin exactly there. When the position is in the later half of that picture (or the
// clip is cut between two pictures of its file) the monitor showed one picture earlier than playing
// did: pausing, then changing something, stepped back. Here the first picture gets the time back at
// which it really begins.
//
// The speed of a clip is a second videorate, behind the first one and the effects. For such a clip the
// first one keeps to the pictures of the file (keepPictures()) instead of a grid that begins at the
// seek position: choosing twice was up to one picture off. The effects between the two get the first
// picture cut again (their time has to be in the segment), the second videorate as it really is.
namespace SeekFrame {
// timeline: a GESTimeline or GESTrack, before clips are added to it. Preview and render alike.
void install(GstElement *timeline);
// For a clip that has a speed. source: the GstElement of a GESVideoSource.
void keepPictures(GstElement *source);
}
