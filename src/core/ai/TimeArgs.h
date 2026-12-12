#ifndef TIMEARGS_H
#define TIMEARGS_H

#include "TimeFmt.h"
#include "core/edit/EditCommands.h"

#include <QJsonObject>
#include <QString>
#include <cmath>

// Time arguments of the MCP tools, shared by ToolRegistry (edit tools) and
// TimelineQueries (read tools' from/to range): exactly one of <base>_s,
// <base>_tc or <base>_frame, snapped to the project frame grid.
namespace McpTime {

inline QJsonObject invalidArg(const QString &message)
{
    return EditCommands::error(QStringLiteral("invalid_argument"), message);
}

inline QString fpsText(double fps)
{
    return QString::number(fps, 'g', 10);
}

// ---- time arguments ------------------------------------------------------
//
// One time = exactly one of <base>_s (seconds, number), <base>_tc ("HH:MM:SS:FF"
// at the project fps, non-drop) or <base>_frame (integer). Snapped to the
// frame grid: frame = round(s * fps), seconds = frame / fps.
struct TimeArg {
    bool given = false;
    qint64 frame = 0;
    double seconds = 0;
    QString form;              // "s" | "tc" | "frame"
    double requestedSeconds = 0;
    bool snapped = false;
};

// prefix: for messages ("keyframes[2]."). Returns an error result or {}.
inline QJsonObject resolveTime(const QJsonObject &a, const QString &base, double fps, TimeArg *out,
                        const QString &prefix = QString())
{
    const QString ks = base + QStringLiteral("_s"), ktc = base + QStringLiteral("_tc"),
                  kf = base + QStringLiteral("_frame");
    const int n = (a.contains(ks) ? 1 : 0) + (a.contains(ktc) ? 1 : 0) + (a.contains(kf) ? 1 : 0);
    *out = TimeArg();
    if (n == 0) return {};
    if (n > 1)
        return invalidArg(QStringLiteral("Give only one of %1%2, %1%3 or %1%4 (they are alternative forms of the same time).")
                           .arg(prefix, ks, ktc, kf));
    out->given = true;
    if (a.contains(ks)) {
        const double s = a.value(ks).toDouble();
        if (!std::isfinite(s) || s < 0) return invalidArg(QStringLiteral("%1%2 must be >= 0").arg(prefix, ks));
        out->form = QStringLiteral("s");
        out->requestedSeconds = s;
        out->frame = TimeFmt::frameOf(s, fps);
    } else if (a.contains(ktc)) {
        QString e;
        if (!TimeFmt::parseTimecode(a.value(ktc).toString(), fps, &out->frame, &e))
            return invalidArg(QStringLiteral("%1%2: %3. Timecodes are HH:MM:SS:FF at the project frame rate (%4 fps; "
                                          "get_project / get_status report it).")
                               .arg(prefix, ktc, e, fpsText(fps)));
        out->form = QStringLiteral("tc");
    } else {
        out->frame = qint64(a.value(kf).toDouble());
        out->form = QStringLiteral("frame");
    }
    out->seconds = TimeFmt::secondsOfFrame(out->frame, fps);
    if (out->form != QLatin1String("s")) out->requestedSeconds = out->seconds;
    out->snapped = std::fabs(out->requestedSeconds - out->seconds) > 1e-9;
    return {};
}

} // namespace McpTime

#endif // TIMEARGS_H
