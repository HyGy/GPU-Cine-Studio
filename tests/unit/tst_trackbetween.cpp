// The clips made of Track Between nodes (src/core/TrackBetween.h): which, where, how long.
#include "core/TrackBetween.h"

#include <QtTest>

namespace {
QVariantMap clip(const QString &id, const QString &track, double start, double length, const QString &over = {}, bool transition = false)
{
    const QString fx = over.isNull() ? QString() : QStringLiteral(R"([{"type":"fade"},{"type":"grade","nodes":[{"id":"n","type":"corrector"},{"id":"b","type":"between","params":{%1}}]}])")
                                                       .arg(over.isEmpty() ? QString() : QStringLiteral(R"("over":"%1")").arg(over));
    return {{"clipId", id}, {"trackId", track}, {"startTime", start}, {"durationSeconds", length}, {"hasVideo", true}, {"hasTransition", transition}, {"effects", fx}};
}
// the clips that were added: "id track start end"
QStringList made(const QVariantList &in)
{
    QStringList out;
    for (const QVariant &v : TrackBetween::expanded(in)) {
        const QVariantMap c = v.toMap();
        if (c.value("clipKind").toString() != QLatin1String("cut")) continue;
        const double s = c.value("startTime").toDouble();
        out << QStringLiteral("%1 %2 %3 %4").arg(c.value("clipId").toString(), c.value("trackId").toString()).arg(s).arg(s + c.value("durationSeconds").toDouble());
    }
    out.sort();
    return out;
}
}

class TstTrackBetween : public QObject
{
    Q_OBJECT
private slots:
    void whichTrack()
    {
        const auto over = [](const QVariantMap &c, int own) { return TrackBetween::overTrack(c.value("effects").toString(), own); };
        QCOMPARE(over(clip("a", "V1", 0, 1), 1), 0);
        QCOMPARE(over(clip("a", "V1", 0, 1, ""), 1), 2);                 // the first one above the clip
        QCOMPARE(over(clip("a", "V1", 0, 1, "V3"), 1), 3);
        QCOMPARE(over(clip("a", "V4", 0, 1, "V3"), 4), 5);               // the clip was moved above it
        QCOMPARE(over(clip("a", "V1", 0, 1, "V3"), 0), 0);
        QString off = clip("a", "V1", 0, 1, "").value("effects").toString();
        QCOMPARE(TrackBetween::overTrack(QString(off).replace(R"("id":"b",)", R"("id":"b","enabled":false,)"), 1), 0);
        QCOMPARE(TrackBetween::overTrack(QString(off).replace(R"("type":"grade",)", R"("type":"grade","enabled":false,)"), 1), 0);
        QCOMPARE(TrackBetween::sourceTrack("V2^1"), QString("V1"));
        QCOMPARE(TrackBetween::sourceTrack("V2"), QString("V2"));
    }
    void clips()
    {
        const QVariantList none{clip("a", "V1", 0, 3), clip("t", "V2", 0, 3)};
        QCOMPARE(TrackBetween::expanded(none), none);
        const QVariantList l{clip("a", "V1", 1, 3, ""), clip("b", "V1", 4, 2), clip("t", "V2", 0, 3)};
        QCOMPARE(made(l), QStringList{"a~cut V2^1 1 4"});
        const QVariantList once = TrackBetween::expanded(l);
        QCOMPARE(once.mid(0, 3), l);
        QCOMPARE(TrackBetween::expanded(once), once);                    // once more changes nothing
        QVariantMap title = clip("t", "V1", 0, 3, ""), sound = clip("s", "V1", 0, 3, "");
        title.insert("clipKind", "title"); sound.insert("hasVideo", false);
        QCOMPARE(made({title, sound}), QStringList());
    }
    void transitions()
    {
        // over 1 s from 3 s: both have it; only one; two different tracks
        QCOMPARE(made({clip("a", "V1", 0, 4, "", true), clip("b", "V1", 3, 3, "")}), (QStringList{"a~cut V2^1 0 4", "b~cut V2^1 3 6"}));
        QCOMPARE(made({clip("a", "V1", 0, 4, "", true), clip("b", "V1", 3, 3)}), (QStringList{"a~cut V2^1 0 4", "b~none1 V2^1 3 4.2"}));
        QCOMPARE(made({clip("a", "V1", 0, 4, {}, true), clip("b", "V1", 3, 3, "")}), (QStringList{"a~none2 V2^1 2.8 4", "b~cut V2^1 3 6"}));
        QCOMPARE(made({clip("a", "V1", 0, 4, "", true), clip("b", "V1", 3, 3, "V3")}),
                 (QStringList{"a~cut V2^1 0 4", "a~none2 V3^1 2.8 4", "b~cut V3^1 3 6", "b~none1 V2^1 3 4.2"}));
        // a short clip between two that have it: one empty clip, not two over each other
        QCOMPARE(made({clip("a", "V1", 0, 4, "", true), clip("b", "V1", 3, 2, {}, true), clip("c", "V1", 4.1, 3, "")}),
                 (QStringList{"a~cut V2^1 0 4", "b~none V2^1 3 5", "c~cut V2^1 4.1 7.1"}));
    }
};
QTEST_GUILESS_MAIN(TstTrackBetween)
#include "tst_trackbetween.moc"
