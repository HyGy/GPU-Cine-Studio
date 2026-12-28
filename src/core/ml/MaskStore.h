#pragma once
#include "MaskMath.h"
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QString>

// The finished object masks, whatever made them: single pictures (a click) and tracks (a mask
// for every picture of a part of a clip). Any thread. A mask is named by a text:
//   "12"          the single picture 12
//   "t3-8200000"  track 3, the picture at 8200000 us of the media
class MaskStore
{
public:
    // A mask of one picture, as small as the model made it: n x n over `cut`.
    struct Frame { MaskMath::Cut cut; int n = 0; QByteArray packed; bool seen = true; };

    int add(const QImage &gray);
    void drop(int id);

    int beginTrack(const QSize &picture, int base);     // a new one, with what `base` has (0 = nothing)
    // before: the last one put in this direction (-1 = none); what was between them goes
    void put(int track, qint64 us, const Frame &f, qint64 before);
    void dropTrack(int track);
    int frames(int track) const;
    QString nameAt(int track, double seconds) const;    // "" = the track has no mask there
    QList<QPointF> ranges(int track) const;             // from, to (s) of the parts it covers

    QImage gray(const QString &name) const;             // null = there is none

private:
    struct Track { QSize picture; QMap<qint64, Frame> frames; qint64 gap = 40000; };
    mutable QMutex m_mutex;
    QHash<int, QImage> m_masks;
    QHash<int, Track> m_tracks;
    int m_next = 1;
};
