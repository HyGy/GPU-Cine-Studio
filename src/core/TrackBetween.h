#ifndef TRACKBETWEEN_H
#define TRACKBETWEEN_H

#include <QString>
#include <QVariantList>

// The "Track Between" node of a clip's grade: what it selects is shown a second
// time, above the video tracks that lie over the clip, up to the chosen one.
//
// In a clip list for an engine this is one more record right above that track,
// for each such clip: {clipId: "<clip>~cut", clipKind: "cut", trackId: "V2^1"}
// (above V2, of a clip on V1). It has no media of its own: its pictures are cut
// out by the clip's grade and handed over inside the pipeline (cpu/gstcut.h), so
// nothing is decoded twice. The project, the timeline and exported timelines
// never have these records.
namespace TrackBetween {

// "V2" -> 2; 0 = not a video track.
int trackNumber(const QString &id);

// The number of the track of the grade's enabled Track Between node, 0 = none.
// A node without one means the first track above (own + 1).
int overTrack(const QString &effectsJson, int ownTrack);

// The clip list with the records, those already there made again.
QVariantList expanded(const QVariantList &clips);

// "V2^1" -> "V1"; any other id as it is.
QString sourceTrack(const QString &trackId);

} // namespace TrackBetween

#endif // TRACKBETWEEN_H
