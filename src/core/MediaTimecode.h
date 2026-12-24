#pragma once

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QtEndian>

// The start timecode of a QuickTime / MP4 file: the first sample of its
// "tmcd" track (cameras and Resolve write one). Only reads box headers and a
// few bytes, no GStreamer. Anything without such a track: valid == false.
namespace MediaTimecode {

struct Start {
    bool valid = false;
    qint64 frames = 0;      // frame number (drop-frame already counted out by the writer)
    double rate = 0.0;      // frames per second the number counts in
};

namespace detail {
struct Box { QByteArray type; qint64 body = 0; qint64 end = 0; };

inline bool next(QFile &f, qint64 pos, qint64 limit, Box &b)
{
    if (pos + 8 > limit || !f.seek(pos)) return false;
    const QByteArray h = f.read(16);
    if (h.size() < 8) return false;
    qint64 size = qFromBigEndian<quint32>(h.constData());
    qint64 head = 8;
    if (size == 1) {
        if (h.size() < 16) return false;
        size = qint64(qFromBigEndian<quint64>(h.constData() + 8));
        head = 16;
    } else if (size == 0) {
        size = limit - pos;
    }
    if (size < head || size > limit - pos) return false;
    b.type = h.mid(4, 4);
    b.body = pos + head;
    b.end = pos + size;
    return true;
}

inline bool find(QFile &f, const Box &in, const char *type, Box &out)
{
    qint64 p = in.body;
    Box b;
    while (next(f, p, in.end, b)) {
        if (b.type == type) { out = b; return true; }
        p = b.end;
    }
    return false;
}

inline QByteArray bytes(QFile &f, qint64 pos, qint64 n)
{
    return f.seek(pos) ? f.read(n) : QByteArray();
}
} // namespace detail

inline Start read(const QString &path)
{
    using namespace detail;
    Start none;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return none;
    const Box file{QByteArray(), 0, f.size()};
    Box moov;
    if (!find(f, file, "moov", moov)) return none;
    qint64 p = moov.body;
    Box trak;
    while (next(f, p, moov.end, trak)) {
        p = trak.end;
        if (trak.type != "trak") continue;
        Box mdia, hdlr, minf, stbl, stsd, stco;
        if (!find(f, trak, "mdia", mdia) || !find(f, mdia, "hdlr", hdlr)) continue;
        if (bytes(f, hdlr.body + 8, 4) != "tmcd") continue;
        if (!find(f, mdia, "minf", minf) || !find(f, minf, "stbl", stbl) || !find(f, stbl, "stsd", stsd)) continue;
        // stsd: version/flags 4, count 4, then the tmcd entry: size 4, type 4,
        // reserved 6, dref 2, reserved 4, flags 4, timescale 4, frame duration 4, frames 1
        const QByteArray d = bytes(f, stsd.body + 8, 36);
        if (d.size() < 33 || d.mid(4, 4) != "tmcd") continue;
        const quint32 flags = qFromBigEndian<quint32>(d.constData() + 20);
        const quint32 scale = qFromBigEndian<quint32>(d.constData() + 24);
        const quint32 dur = qFromBigEndian<quint32>(d.constData() + 28);
        if ((flags & 8) || scale == 0 || dur == 0) continue;      // 8 = a counter, not a time
        qint64 at = -1;
        if (find(f, stbl, "stco", stco)) {
            const QByteArray o = bytes(f, stco.body + 4, 8);
            if (o.size() == 8 && qFromBigEndian<quint32>(o.constData()) > 0) at = qFromBigEndian<quint32>(o.constData() + 4);
        } else if (find(f, stbl, "co64", stco)) {
            const QByteArray o = bytes(f, stco.body + 4, 12);
            if (o.size() == 12 && qFromBigEndian<quint32>(o.constData()) > 0) at = qint64(qFromBigEndian<quint64>(o.constData() + 4));
        }
        if (at < 0) continue;
        const QByteArray s = bytes(f, at, 4);
        if (s.size() != 4) continue;
        Start r;
        r.frames = qFromBigEndian<qint32>(s.constData());
        r.rate = double(scale) / double(dur);
        r.valid = r.frames >= 0;
        return r;
    }
    return none;
}

} // namespace MediaTimecode
