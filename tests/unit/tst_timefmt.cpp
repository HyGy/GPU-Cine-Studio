// TimeFmt (src/core/ai/TimeFmt.h): frames, non-drop timecode, durations.
#include <QtTest>

#include "core/ai/TimeFmt.h"

class TstTimeFmt : public QObject {
    Q_OBJECT
private slots:
    void frames()
    {
        QCOMPARE(TimeFmt::frameOf(0, 25), qint64(0));
        QCOMPARE(TimeFmt::frameOf(4.0, 25), qint64(100));
        QCOMPARE(TimeFmt::frameOf(1.0 / 25 * 0.49, 25), qint64(0));
        QCOMPARE(TimeFmt::frameOf(1.0 / 25 * 0.51, 25), qint64(1));
        QCOMPARE(TimeFmt::frameOf(-3, 25), qint64(0));
        QCOMPARE(TimeFmt::frameOf(10.0, 30000.0 / 1001), qint64(300));   // 299.7 -> 300
    }
    void timecodes_data()
    {
        QTest::addColumn<double>("seconds");
        QTest::addColumn<double>("fps");
        QTest::addColumn<QString>("tc");
        QTest::newRow("0") << 0.0 << 25.0 << "00:00:00:00";
        QTest::newRow("25fps 13s") << 13.0 << 25.0 << "00:00:13:00";
        QTest::newRow("25fps frame") << 3.52 << 25.0 << "00:00:03:13";
        QTest::newRow("hour") << 3723.04 << 25.0 << "01:02:03:01";
        // 23.976: frames counted at 24 (NDF); 1001 s of real time = 24000 frames = 1000 s TC.
        QTest::newRow("23.976") << 1001.0 << 24000.0 / 1001 << "00:16:40:00";
        QTest::newRow("29.97") << 1001.0 << 30000.0 / 1001 << "00:16:40:00";
        QTest::newRow("59.94") << 1.0 << 60000.0 / 1001 << "00:00:01:00";   // round(59.94) = 60 frames = 1 s NDF
        QTest::newRow("120") << 0.5 << 120.0 << "00:00:00:060";
    }
    void timecodes()
    {
        QFETCH(double, seconds);
        QFETCH(double, fps);
        QFETCH(QString, tc);
        QCOMPARE(TimeFmt::timecode(seconds, fps), tc);
    }
    // MCP S2 time arguments: HH:MM:SS:FF at the project fps <-> frames.
    void parseTimecodes()
    {
        qint64 f = -1;
        QString e;
        QVERIFY(TimeFmt::parseTimecode("00:01:48:12", 24.0, &f, &e));
        QCOMPARE(f, qint64(108 * 24 + 12));
        QCOMPARE(TimeFmt::secondsOfFrame(f, 24.0), 108.5);
        QVERIFY(TimeFmt::parseTimecode("00:01:49:18", 24.0, &f));
        QCOMPARE(TimeFmt::secondsOfFrame(f, 24.0), 109.75);
        QVERIFY(TimeFmt::parseTimecode("01:00:00:00", 25.0, &f));
        QCOMPARE(f, qint64(90000));
        // 29.97: non-drop frame counting at the nominal 30.
        const double ntsc = 30000.0 / 1001.0;
        QVERIFY(TimeFmt::parseTimecode("00:00:10:15", ntsc, &f));
        QCOMPARE(f, qint64(315));
        QCOMPARE(TimeFmt::timecodeOfFrame(315, ntsc), QStringLiteral("00:00:10:15"));
        QVERIFY(TimeFmt::parseTimecode("00;00;10;15", ntsc, &f));
        QCOMPARE(f, qint64(315));
        // Round trip at several rates.
        for (double fps : {24.0, 25.0, ntsc, 24000.0 / 1001.0, 50.0}) {
            for (qint64 fr : {0LL, 1LL, 23LL, 1000LL, 86399LL}) {
                QVERIFY(TimeFmt::parseTimecode(TimeFmt::timecodeOfFrame(fr, fps), fps, &f));
                QCOMPARE(f, fr);
                QCOMPARE(TimeFmt::frameOf(TimeFmt::secondsOfFrame(fr, fps), fps), fr);
            }
        }
        // Refused, with a reason.
        for (const char *bad : {"00:00:01:24", "00:60:00:00", "00:00:60:00", "1:2", "00:00:01.5",
                                "aa:bb:cc:dd", "", "00:00:01:-1"}) {
            e.clear();
            QVERIFY2(!TimeFmt::parseTimecode(QString::fromLatin1(bad), 24.0, &f, &e), bad);
            QVERIFY2(!e.isEmpty(), bad);
        }
        QVERIFY(TimeFmt::parseTimecode("00:00:01:24", 25.0, &f));
    }

    void durations()
    {
        QCOMPARE(TimeFmt::parseDuration("00:00:10.00"), 10.0);
        QCOMPARE(TimeFmt::parseDuration("1:02:03.5"), 3723.5);
        QCOMPARE(TimeFmt::parseDuration("12.5"), 12.5);
        QCOMPARE(TimeFmt::parseDuration("02:03"), 123.0);
        QCOMPARE(TimeFmt::parseDuration(""), -1.0);
        QCOMPARE(TimeFmt::parseDuration("abc"), -1.0);
        QCOMPARE(TimeFmt::parseDuration("1:2:3:4"), -1.0);
    }
};

QTEST_GUILESS_MAIN(TstTimeFmt)
#include "tst_timefmt.moc"
