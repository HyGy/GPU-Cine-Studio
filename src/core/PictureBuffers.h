#ifndef PICTUREBUFFERS_H
#define PICTUREBUFFERS_H

#include <QtGlobal>

// GES lets finished pictures wait in front of the sink and behind every nested
// timeline, 2 seconds of them whatever their size: 48 pictures, 1.15 GB of
// video memory each with a 3840x1640 canvas (measured 2026-12-26). A budget in
// bytes instead. The one at the sink hides the time a wipe or a nested timeline
// needs to start: about a second is needed there (with 10 pictures playback
// stood still for 0.4 - 1.4 s), the nested one can be small behind it.
namespace PictureBuffers {
constexpr int kSinkMb = 640;   // Settings > Playback; 0 = the 2 seconds of GES
constexpr qint64 kNestedBytes = 128ll * 1024 * 1024;

inline uint count(int width, int height, qint64 budget)
{
    const qint64 picture = qMax<qint64>(1, qint64(width) * height * 4);
    return uint(qBound(qint64(4), budget / picture, qint64(60)));
}
}

#endif // PICTUREBUFFERS_H
