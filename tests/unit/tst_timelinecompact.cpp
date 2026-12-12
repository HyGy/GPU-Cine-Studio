// TimelineCompact (src/core/ai/TimelineCompact.h): time units, compact rows,
// JSON size estimation and the size budget behind get_timeline's paging cap.
#include <QtTest>

#include <QJsonDocument>

#include "core/ai/TimelineCompact.h"

using namespace TimelineCompact;

class TstTimelineCompact : public QObject {
    Q_OBJECT
private slots:
    void units()
    {
        Unit u;
        QVERIFY(parseUnit("frames", &u) && u == Unit::Frames);
        QVERIFY(parseUnit("seconds", &u) && u == Unit::Seconds);
        QVERIFY(parseUnit("timecode", &u) && u == Unit::Timecode);
        QVERIFY(!parseUnit("ms", &u));
        QCOMPARE(unitName(Unit::Timecode), QStringLiteral("timecode"));
    }

    void timeValues()
    {
        // 24 fps: 10.5 s = frame 252 = 00:00:10:12
        QCOMPARE(timeValue(10.5, 24, Unit::Frames).toDouble(), 252.0);
        QCOMPARE(timeValue(10.5, 24, Unit::Seconds).toDouble(), 10.5);
        QCOMPARE(timeValue(10.5, 24, Unit::Timecode).toString(), QStringLiteral("00:00:10:12"));
        // 23.976: the frame count differs from 24 fps for the same seconds
        const double f23 = 24000.0 / 1001.0;
        QCOMPARE(timeValue(10.0, f23, Unit::Frames).toDouble(), 240.0);
        QCOMPARE(timeValue(10.0, 24, Unit::Frames).toDouble(), 240.0);
        QCOMPARE(timeValue(60.0, f23, Unit::Frames).toDouble(), 1439.0);
        QCOMPARE(timeValue(60.0, 24, Unit::Frames).toDouble(), 1440.0);
        QCOMPARE(timeValue(1.0 / 3.0, 30, Unit::Seconds).toDouble(), 0.333333);
        QCOMPARE(timeValue(-1, 24, Unit::Frames).toDouble(), 0.0);
        // durations: frame distance of the snapped endpoints
        QCOMPARE(durationValue(10, 34, 1.0, 24, Unit::Frames).toDouble(), 24.0);
        QCOMPARE(durationValue(10, 34, 1.0, 24, Unit::Timecode).toString(), QStringLiteral("00:00:01:00"));
        QCOMPARE(durationValue(10, 34, 1.0004, 24, Unit::Seconds).toDouble(), 1.0004);
        QCOMPARE(durationValue(34, 10, 0.0, 24, Unit::Frames).toDouble(), 0.0);
    }

    void flags()
    {
        QCOMPARE(flagString(true, false, false, false), QStringLiteral("V"));
        QCOMPARE(flagString(true, true, false, true), QStringLiteral("VAM"));
        QCOMPARE(flagString(false, false, true, false), QStringLiteral("T"));
        QCOMPARE(flagString(false, false, false, false), QString());
    }

    void trimming()
    {
        QCOMPARE(trimRow(QJsonArray{"a", 1, QJsonValue(QJsonValue::Null), ""}), (QJsonArray{"a", 1}));
        QCOMPARE(trimRow(QJsonArray{"a", QJsonValue(QJsonValue::Null), "x"}), (QJsonArray{"a", QJsonValue(QJsonValue::Null), "x"}));
        QCOMPARE(trimRow(QJsonArray{0, false}), (QJsonArray{0, false}));   // 0 / false are values
        QVERIFY(trimRow(QJsonArray{QJsonValue(QJsonValue::Null)}).isEmpty());
    }

    // The estimate must equal what QJsonDocument writes (Compact).
    void sizeIsExact()
    {
        const QJsonArray rows{
            QJsonArray{"clip_1_1", 120, 75, 0, "item_1_1", "VA", "clip_1_2"},
            QJsonArray{"x", 0.1, 1.0 / 3.0, -5, true, false, QJsonValue(QJsonValue::Null), QStringLiteral("a\"b\\c\né€")},
            QJsonArray{},
            QJsonArray{QJsonObject{{"k", QJsonArray{1, 2.5}}, {"keyframes", 3}}, QJsonObject{}},
            QJsonArray{1e20, 12345678901.0, 1.5e-7, QString(), QStringLiteral("\U0001F600")},
        };
        for (const QJsonValue &v : rows) {
            const QByteArray real = QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
            QCOMPARE(jsonSize(v), qint64(real.size() - 2));   // minus the outer [ ]
        }
        QJsonObject o{{"a", QJsonArray{1, 2}}, {"bb", QStringLiteral("x")}, {"c", QJsonObject{{"d", 1.25}}}};
        QCOMPARE(jsonSize(o), qint64(QJsonDocument(o).toJson(QJsonDocument::Compact).size()));
    }

    void budget()
    {
        SizeBudget b(100, 40);       // 60 bytes for items
        QVERIFY(b.tryAdd(30));
        QVERIFY(b.tryAdd(30));
        QVERIFY(!b.tryAdd(1));
        QCOMPARE(b.items(), 2);
        QCOMPARE(b.used(), qint64(100));
        // the first item is accepted even when it alone is over the cap
        SizeBudget big(10, 0);
        QVERIFY(big.tryAdd(500));
        QVERIFY(!big.tryAdd(1));
        QCOMPARE(big.items(), 1);
        // a page of N equal rows fits exactly floor((cap - reserve) / row)
        SizeBudget p(1000, 100);
        int n = 0;
        while (p.tryAdd(37)) ++n;
        QCOMPARE(n, (1000 - 100) / 37);
    }
};

QTEST_GUILESS_MAIN(TstTimelineCompact)
#include "tst_timelinecompact.moc"
