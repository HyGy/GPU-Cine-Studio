#include "TrackBetween.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <algorithm>

#define S(x) QStringLiteral(x)

constexpr double kFillSec = 0.2;        // how far a filler reaches past a transition

static QJsonObject gradeOf(const QString &effectsJson)
{
    for (const QJsonValue &v : QJsonDocument::fromJson(effectsJson.toUtf8()).array())
        if (v.toObject().value(S("type")).toString() == QLatin1String("grade")) return v.toObject();
    return QJsonObject();
}

namespace TrackBetween {

int trackNumber(const QString &id)
{
    return id.startsWith(QLatin1Char('V')) ? id.mid(1).toInt() : 0;
}

int overTrack(const QString &effectsJson, int ownTrack)
{
    if (ownTrack <= 0 || !effectsJson.contains(QLatin1String("\"between\""))) return 0;
    const QJsonObject grade = gradeOf(effectsJson);
    if (!grade.value(S("enabled")).toBool(true)) return 0;
    for (const QJsonValue &v : grade.value(S("nodes")).toArray()) {
        const QJsonObject n = v.toObject();
        if (n.value(S("type")).toString() != QLatin1String("between") || !n.value(S("enabled")).toBool(true)) continue;
        return qMax(ownTrack + 1, trackNumber(n.value(S("params")).toObject().value(S("over")).toString()));
    }
    return 0;
}

QString sourceTrack(const QString &trackId)
{
    const qsizetype i = trackId.indexOf(QLatin1Char('^'));
    return i < 0 ? trackId : QLatin1Char('V') + trackId.mid(i + 1);
}

QVariantList expanded(const QVariantList &clips)
{
    struct Rec { QVariantMap clip; double start, end; int over; };
    QVariantList out;
    QMap<int, QVector<Rec>> tracks;     // the clips of the tracks that have such a node
    out.reserve(clips.size());
    bool any = false;
    for (const QVariant &v : clips) {
        const QVariantMap c = v.toMap();
        if (c.value(S("clipKind")).toString() == QLatin1String("cut")) continue;
        out.append(v);
        const int own = trackNumber(c.value(S("trackId")).toString());
        if (own <= 0 || !c.value(S("hasVideo"), true).toBool()) continue;
        const double start = c.value(S("startTime")).toDouble(), d = c.value(S("durationSeconds")).toDouble();
        const int over = d > 0 && c.value(S("clipKind")).toString() != QLatin1String("title") ? overTrack(c.value(S("effects")).toString(), own) : 0;
        any = any || over;
        if (d > 0) tracks[own].append({c, start, start + d, over});
    }
    if (!any) return out;

    for (auto it = tracks.begin(); it != tracks.end(); ++it) {
        QVector<Rec> &recs = it.value();
        std::stable_sort(recs.begin(), recs.end(), [](const Rec &a, const Rec &b) { return a.start < b.start; });
        const auto record = [&](const Rec &r, int over, const QString &tail, double start, double end) {
            QVariantMap m;
            for (const QString &k : {S("hasTransition"), S("transitionDuration"), S("transitionType"), S("transitionBorder"), S("transitionInvert")})
                if (r.clip.contains(k)) m.insert(k, r.clip.value(k));
            m.insert(S("clipId"), r.clip.value(S("clipId")).toString() + tail);
            m.insert(S("clipKind"), S("cut"));
            m.insert(S("trackId"), QStringLiteral("V%1^%2").arg(over).arg(it.key()));
            m.insert(S("startTime"), start);
            m.insert(S("durationSeconds"), end - start);
            m.insert(S("hasVideo"), true);
            m.insert(S("hasAudio"), false);
            out.append(m);
        };
        for (qsizetype i = 0; i < recs.size(); ++i) {
            const Rec &r = recs[i];
            if (r.over) record(r, r.over, S("~cut"), r.start, r.end);
            // A transition with a clip that has nothing above that track: the part cut out comes
            // and goes with the picture, against an empty clip over the length of the transition.
            const auto over = [&](qsizetype k) { return k >= 0 && k < recs.size() ? recs[k].over : 0; };
            const bool in = i > 0 && recs[i - 1].end > r.start + 1e-6, next = i + 1 < recs.size() && recs[i + 1].start < r.end - 1e-6;
            const int a = in && over(i - 1) != r.over ? over(i - 1) : 0, b = next && over(i + 1) != r.over ? over(i + 1) : 0;
            const double headEnd = a ? qMin(r.end, recs[i - 1].end + kFillSec) : 0, tailStart = b ? qMax(r.start, recs[i + 1].start - kFillSec) : 0;
            if (a && a == b && headEnd > tailStart - kFillSec) {
                record(r, a, S("~none"), r.start, r.end);
                continue;
            }
            if (a) {
                Rec head = r;       // (the transition at the clip's end is not this one's)
                head.clip.remove(S("hasTransition"));
                record(head, a, S("~none1"), r.start, headEnd);
            }
            if (b) record(r, b, S("~none2"), tailStart, r.end);
        }
    }
    return out;
}

} // namespace TrackBetween
