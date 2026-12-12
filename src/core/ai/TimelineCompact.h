#ifndef TIMELINECOMPACT_H
#define TIMELINECOMPACT_H

#include "TimeFmt.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocale>
#include <QString>

#include <cmath>

// Pure helpers of the get_timeline read tool (compact whole-timeline JSON):
// time units, compact array rows, JSON size estimation and the size budget
// that decides where a page is cut. Header-only, no app dependencies (unit
// tested by tests/unit/tst_timelinecompact.cpp).
namespace TimelineCompact {

// ONE time unit per response; every time value (start, dur, in, keyframe
// times, transition start ...) uses it.
enum class Unit { Frames, Seconds, Timecode };

inline bool parseUnit(const QString &s, Unit *u)
{
    if (s == QLatin1String("frames")) { *u = Unit::Frames; return true; }
    if (s == QLatin1String("seconds")) { *u = Unit::Seconds; return true; }
    if (s == QLatin1String("timecode")) { *u = Unit::Timecode; return true; }
    return false;
}

inline QString unitName(Unit u)
{
    switch (u) {
    case Unit::Frames: return QStringLiteral("frames");
    case Unit::Seconds: return QStringLiteral("seconds");
    case Unit::Timecode: return QStringLiteral("timecode");
    }
    return QStringLiteral("frames");
}

inline double round6(double v)
{
    return std::round(v * 1e6) / 1e6;
}

// A point in time (timeline position, source offset, ...) in `u`.
// Frames: round(s * fps); seconds: s rounded to microseconds; timecode:
// non-drop HH:MM:SS:FF of that frame.
inline QJsonValue timeValue(double seconds, double fps, Unit u)
{
    switch (u) {
    case Unit::Frames: return double(TimeFmt::frameOf(seconds, fps));
    case Unit::Seconds: return round6(seconds < 0 ? 0 : seconds);
    case Unit::Timecode: return TimeFmt::timecode(seconds, fps);
    }
    return 0;
}

// A duration given as the frame distance of two grid-snapped points
// (frames, like list_clips durationFrames) or as exact seconds.
inline QJsonValue durationValue(qint64 startFrame, qint64 endFrame, double seconds, double fps, Unit u)
{
    const qint64 n = endFrame > startFrame ? endFrame - startFrame : 0;
    switch (u) {
    case Unit::Frames: return double(n);
    case Unit::Seconds: return round6(seconds < 0 ? 0 : seconds);
    case Unit::Timecode: return TimeFmt::timecodeOfFrame(n, fps);
    }
    return 0;
}

// Clip flags: V video, A audio, T title (generated text clip), M media missing.
inline QString flagString(bool video, bool audio, bool title, bool missing)
{
    QString f;
    if (video) f += QLatin1Char('V');
    if (audio) f += QLatin1Char('A');
    if (title) f += QLatin1Char('T');
    if (missing) f += QLatin1Char('M');
    return f;
}

// Drops trailing null / empty-string cells (rows may be shorter than the
// column header; the missing cells mean "null / none").
inline QJsonArray trimRow(QJsonArray row)
{
    while (!row.isEmpty()) {
        const QJsonValue v = row.last();
        if (v.isNull() || (v.isString() && v.toString().isEmpty())) row.removeLast();
        else break;
    }
    return row;
}

// Size in bytes of `v` as compact JSON (what QJsonDocument::Compact writes);
// exact for everything the tool emits, without serializing.
inline qint64 jsonSize(const QJsonValue &v)
{
    switch (v.type()) {
    case QJsonValue::Null: return 4;
    case QJsonValue::Bool: return v.toBool() ? 4 : 5;
    case QJsonValue::Double: {
        const double d = v.toDouble();
        if (d == std::floor(d) && std::fabs(d) < 1e15) return QByteArray::number(qint64(d)).size();
        return QByteArray::number(d, 'g', QLocale::FloatingPointShortest).size();
    }
    case QJsonValue::String: {
        const QString s = v.toString();
        qint64 n = 2;
        for (const QChar c : s) {
            if (c == QLatin1Char('"') || c == QLatin1Char('\\')) n += 2;
            else if (c.unicode() < 0x20) n += (c.unicode() == '\n' || c.unicode() == '\t' || c.unicode() == '\r') ? 2 : 6;
            else if (c.unicode() < 0x80) n += 1;
            else if (c.unicode() < 0x800) n += 2;
            else if (c.isSurrogate()) n += 2;   // a pair is 4 bytes
            else n += 3;
        }
        return n;
    }
    case QJsonValue::Array: {
        const QJsonArray a = v.toArray();
        qint64 n = 2 + (a.isEmpty() ? 0 : a.size() - 1);
        for (const QJsonValue &x : a) n += jsonSize(x);
        return n;
    }
    case QJsonValue::Object: {
        const QJsonObject o = v.toObject();
        qint64 n = 2 + (o.isEmpty() ? 0 : o.size() - 1);
        for (auto it = o.begin(); it != o.end(); ++it) n += jsonSize(QJsonValue(it.key())) + 1 + jsonSize(it.value());
        return n;
    }
    case QJsonValue::Undefined: return 0;
    }
    return 0;
}

// Decides how many items fit under a byte cap. The first item is always
// accepted (a page is never empty because one item is huge).
class SizeBudget {
public:
    explicit SizeBudget(qint64 cap, qint64 reserved = 0) : m_cap(cap), m_used(reserved) {}
    // Adds `bytes` when it fits (or when nothing has been accepted yet).
    bool tryAdd(qint64 bytes)
    {
        if (m_items > 0 && m_used + bytes > m_cap) return false;
        m_used += bytes;
        ++m_items;
        return true;
    }
    qint64 used() const { return m_used; }
    int items() const { return m_items; }

private:
    qint64 m_cap;
    qint64 m_used;
    int m_items = 0;
};

} // namespace TimelineCompact

#endif // TIMELINECOMPACT_H
