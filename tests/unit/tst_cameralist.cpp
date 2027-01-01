// The list of cameras and lenses (src/core/CameraList.h), with the file that comes with the program.
#include <QtTest>
#include <QTemporaryDir>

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
