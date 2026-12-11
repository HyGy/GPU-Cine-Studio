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
