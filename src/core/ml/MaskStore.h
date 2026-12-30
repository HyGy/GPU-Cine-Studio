#pragma once
#include "MaskMath.h"
#include <QHash>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <memory>

// The object masks, whatever made them. Any thread.
//
// Finished ones are files below the project's folder, masks/<000>/<media>_<number>.gcsmask (format:
// src/core/gl/gstobjectmask.h): a clicked frame, or a track with a mask for every frame of a part of
// the clip. They never change: a correction is a new file. A node's grade lists its files
// (params.objectMask.layers), a later one counts before an earlier one.
//
// A mask is named by a text:
//   "masks/000/x.gcsmask#8200000"  of a file, the frame at 8200000 us of the media
//   "12"                           a first look at a click, only in memory
//   "t3#8200000"                   of the track that is being made
class MaskStore
{
public:
    // A mask of one frame, as small as the model made it: w x h over `cut`.
    struct Frame { MaskMath::Cut cut; int w = 0, h = 0; QByteArray packed; bool seen = true; };
    static Frame whole(const QImage &gray, const QSize &picture);

    void setDir(const QString &projectDir);
    bool copyTo(const QString &newProjectDir);
    QString folder() const;
    QString path(const QString &file) const;            // "" without a project's folder
    QString newFile(const QString &media) const;        // a name that is not in use, relative to the project
    // "" or why not. name: of the media, for the list of what the program made
    static QString write(const QString &path, const QString &name, const QSize &picture, qint64 gap, const QMap<qint64, Frame> &frames);
    QVariantList files() const;                         // [{file, name, bytes}]
    bool has(const QString &file) const;

    int add(const QImage &gray);
    void drop(int id);

    int beginTrack(const QSize &picture);
    // before: the last one put in this direction (-1 = none); what was between them goes
    void put(int track, qint64 us, const Frame &f, qint64 before);
    void dropTrack(int track);
    int frames(int track) const;
    QString nameAt(int track, double seconds) const;    // "" = the track has no mask there
    QList<QPointF> ranges(int track) const;             // from, to (s) of the parts it covers
    QString save(int track, const QString &path, const QString &name) const;       // path: absolute. "" or why not

    QString nameAt(const QStringList &files, double seconds) const;
    QList<QPointF> ranges(const QStringList &files) const;

    QImage gray(const QString &name) const;             // at the working size; null = there is none
    struct Raw { QSize picture; MaskMath::Cut cut; int w = 0, h = 0; QByteArray v; bool seen = true; };
    Raw raw(const QString &name) const;                 // as its model made it
    QList<qint64> times(const QString &file, qint64 *gap = nullptr) const;     // us of its frames, in order
    // in colour, finished as the grade finishes it
    QImage overlay(const QString &name, double grow, double soft, bool invert, QRgb tint = qRgb(40, 200, 255)) const;

private:
    struct Track { QSize picture; QMap<qint64, Frame> frames; qint64 gap = 40000; };
    mutable QMutex m_mutex;
    QString m_dir;
    QList<QPair<QString, QString>> m_moves;             // Save As while a track is made: folder of before, of now
    QHash<int, QImage> m_masks;
    QHash<int, Track> m_tracks;
    int m_next = 1;
};
