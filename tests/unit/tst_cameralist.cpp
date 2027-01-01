// The list of cameras and lenses (src/core/CameraList.h), with the file that comes with the program.
#include <QtTest>
#include <QTemporaryDir>
#include <QtEndian>

#include "core/CameraList.h"

class TestCameraList : public QObject
{
    Q_OBJECT
private slots:
    void shipped()
    {
        CameraList l(nullptr, {QStringLiteral(GCS_SOURCE_DIR "/data/cameras")});
        QVERIFY(l.find({}, 0, 0).size() > 9000);
        const QVariantList osmo = l.find(QStringLiteral("DJI osmo action 1"), 4000, 3000);
        QVERIFY(!osmo.isEmpty());
        const QVariantMap c = l.camera(osmo.first().toMap().value(QStringLiteral("id")).toString());
        QCOMPARE(c.value(QStringLiteral("width")).toInt(), 4000);
        QVERIFY(c.value(QStringLiteral("fov")).toDouble() > 110 && c.value(QStringLiteral("fov")).toDouble() < 125);
        QCOMPARE(c.value(QStringLiteral("distortion")).toList().size(), 4);
        for (const QVariant &v : l.find({}, 1920, 1080)) {
            const QVariantMap one = l.camera(v.toMap().value(QStringLiteral("id")).toString());
            QVERIFY(qAbs(one.value(QStringLiteral("width")).toDouble() / one.value(QStringLiteral("height")).toDouble() - 16.0 / 9) < 0.021);
            break;
        }
    }
    void model_data()
    {
        QTest::addColumn<QByteArray>("moov");
        QTest::addColumn<QString>("model");
        const auto box = [](const char *t, const QByteArray &in) { QByteArray n(4, 0); qToBigEndian<quint32>(quint32(in.size() + 8), n.data()); return n + QByteArray(t, 4) + in; };
        const auto value = [&](const char *t, const char *s) { return box(t, box("data", QByteArray(8, 0) + s)); };
        const QByteArray hdlr = box("hdlr", QByteArray(24, 0));
        QTest::newRow("dji's own") << box("udta", box("\251rec", "abc") + box("\251mdl", QByteArray("DJI Osmo Action\0\0\0\0", 19))) << "DJI Osmo Action";
        QTest::newRow("quicktime") << box("udta", box("\251mak", QByteArray("\0\5\0\0Canon", 9)) + box("\251mod", QByteArray("\0\3\0\0R5C", 7))) << "Canon R5C";
        QTest::newRow("encoder") << box("udta", box("meta", QByteArray(4, 0) + hdlr + box("ilst", value("\251too", "DJI OsmoAction4")))) << "DJI OsmoAction4";
        QTest::newRow("a program") << box("udta", box("meta", QByteArray(4, 0) + hdlr + box("ilst", value("\251too", "Lavf60.16")))) << "";
        const QByteArray keys = box("keys", QByteArray("\0\0\0\0\0\0\0\2", 8) + box("mdta", "com.apple.quicktime.make") + box("mdta", "com.apple.quicktime.model"));
        QTest::newRow("phone") << box("meta", hdlr + keys + box("ilst", value("\0\0\0\1", "Apple") + value("\0\0\0\2", "iPhone 15"))) << "Apple iPhone 15";
        QTest::newRow("broken") << QByteArray("\xff\xff\xff\xffudta\0\0", 10) << "";
    }
    void model()
    {
        QFETCH(QByteArray, moov);
        QTemporaryDir dir;
        QFile f(dir.filePath(QStringLiteral("a.mp4")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        QByteArray n(4, 0);
        qToBigEndian<quint32>(quint32(moov.size() + 8), n.data());
        f.write(QByteArray("\0\0\0\14ftypisom", 12) + QByteArray("\0\0\0\12mdatxx", 10) + n + "moov" + moov);
        f.close();
        QTEST(CameraList::readModel(f.fileName()), "model");
    }
    void match()
    {
        CameraList l(nullptr, {QStringLiteral(GCS_SOURCE_DIR "/data/cameras")});
        const QVariantMap a = l.match(QStringLiteral("DJI Osmo Action"), 4000, 3000, 30000 / 1001.0);
        QVERIFY2(a.value(QStringLiteral("name")).toString().endsWith(QLatin1String("Action")) || a.value(QStringLiteral("name")).toString().endsWith(QLatin1String("Action 1")), qPrintable(a.value(QStringLiteral("name")).toString()));
        QCOMPARE(a.value(QStringLiteral("width")).toInt(), 4000);
        QVERIFY(a.value(QStringLiteral("fov")).toDouble() > 112 && a.value(QStringLiteral("fov")).toDouble() < 122);
        const QVariantMap b = l.match(QStringLiteral("DJI OsmoPocket3"), 3840, 2160, 59.94);
        QVERIFY2(b.value(QStringLiteral("name")).toString().contains(QLatin1String("Pocket3")), qPrintable(b.value(QStringLiteral("name")).toString()));
        QVERIFY(l.match(QStringLiteral("DJI OsmoAction4"), 3840, 2160, 50).isEmpty());        // (not known there; never another one)
        QVERIFY(l.match(QStringLiteral("Nobody X9"), 3840, 2160, 50).isEmpty() && l.match({}, 3840, 2160, 50).isEmpty());
    }
    void own()
    {
        QTemporaryDir dir;
        const auto put = [&](const char *name, const QByteArray &text) { QFile f(dir.filePath(QLatin1String(name))); QVERIFY(f.open(QIODevice::WriteOnly)); f.write(text); };
        put("a.json", R"({"format":1,"cameras":[{"id":"my","brand":"Acme","camera":"One","width":1920,"height":1080,"fov":90},{"id":"my","brand":"Twice","width":1920,"height":1080},{"id":"nosize"}]})");
        put("b.json", "not json");
        put("c.json", R"({"format":2,"cameras":[{"id":"later","width":1,"height":1}]})");
        CameraList l(nullptr, {dir.path(), QStringLiteral("/nowhere")});
        QCOMPARE(l.find({}, 0, 0).size(), 1);
        QCOMPARE(l.camera(QStringLiteral("my")).value(QStringLiteral("name")).toString(), QStringLiteral("Acme One"));
        QVERIFY(l.find({}, 4000, 3000).isEmpty() && l.camera(QStringLiteral("later")).isEmpty() && l.camera({}).isEmpty());
    }
};
QTEST_GUILESS_MAIN(TestCameraList)
#include "tst_cameralist.moc"
