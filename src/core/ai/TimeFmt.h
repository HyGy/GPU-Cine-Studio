#ifndef TIMEFMT_H
#define TIMEFMT_H

#include <QString>
#include <QStringList>
#include <cmath>

// Seconds <-> frames <-> timecode for the MCP read tools (plan 2.7).
// frame = round(s * fps); timecode HH:MM:SS:FF NON-DROP: frames are counted
// at the nominal integer rate (round(fps): 24 for 23.976, 30 for 29.97,
// 60 for 59.94), so a 29.97 timecode runs slightly slower than the wall
// clock - the usual NDF convention. Negative inputs clamp to 0.
namespace TimeFmt {

inline qint64 frameOf(double seconds, double fps)
{
    if (!(fps > 0) || !(seconds > 0)) return 0;
    return qint64(std::llround(seconds * fps));
}

inline int nominalRate(double fps)
{
    const int r = int(std::lround(fps));
    return r > 0 ? r : 1;
}

inline QString timecodeOfFrame(qint64 frame, double fps)
{
    if (frame < 0) frame = 0;
    const int base = nominalRate(fps);
    const qint64 ff = frame % base;
    const qint64 totalSec = frame / base;
    const qint64 ss = totalSec % 60;
    const qint64 mm = (totalSec / 60) % 60;
    const qint64 hh = totalSec / 3600;
    return QStringLiteral("%1:%2:%3:%4")
        .arg(hh, 2, 10, QLatin1Char('0'))
        .arg(mm, 2, 10, QLatin1Char('0'))
        .arg(ss, 2, 10, QLatin1Char('0'))
        .arg(ff, base >= 100 ? 3 : 2, 10, QLatin1Char('0'));
}

inline QString timecode(double seconds, double fps)
{
    return timecodeOfFrame(frameOf(seconds, fps), fps);
}

// "00:00:10.00", "1:02:03.5", "12.5", "02:03" -> seconds; -1 when unparsable.
inline double parseDuration(const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) return -1;
    const QStringList parts = t.split(QLatin1Char(':'));
    if (parts.size() > 3) return -1;
    double total = 0;
    for (const QString &p : parts) {
        bool ok = false;
        const double v = p.toDouble(&ok);
        if (!ok || v < 0) return -1;
        total = total * 60 + v;
    }
    return total;
}

} // namespace TimeFmt

#endif // TIMEFMT_H
