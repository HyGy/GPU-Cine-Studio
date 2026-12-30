// What the timelines use of the recordings' objects (src/core/ObjectLinks.h), with mask files made here:
// a square of 40 x 40 that moves over a picture of 1000 x 500, 10 pictures a second.
#include "core/ObjectFile.h"
#include "core/ObjectLinks.h"
#include "core/ml/MaskStore.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <functional>

namespace {
const QSize kPicture(1000, 500);
using Place = std::function<QRect(double)>;             // an empty one: not seen

QVariantMap clip(double start, double length, double offset, const QString &track = "V1", double speed = 1, const QString &effects = {})
{
    return {{"itemPath", "file:///m/a.mov"}, {"startTime", start}, {"durationSeconds", length}, {"sourceOffset", offset}, {"trackId", track}, {"hasVideo", true}, {"speed", speed}, {"effects", effects}};
}
QVariantMap title(double start, double length) { return {{"clipKind", "title"}, {"startTime", start}, {"durationSeconds", length}, {"sourceOffset", 0.0}, {"trackId", "V3"}, {"hasVideo", true}}; }
double at(const QVariantMap &params, const char *name, double t)
{
    const QVariant p = params.value(QLatin1String(name));
    if (p.typeId() != QMetaType::QVariantMap) return p.toDouble();
    const QVariantList k = p.toMap().value("kf").toList();
    const auto g = [&](qsizetype i, const char *n) { return k[i].toMap().value(QLatin1String(n)).toDouble(); };
    if (t <= g(0, "t")) return g(0, "v");
    for (qsizetype i = 1; i < k.size(); ++i) if (t <= g(i, "t")) return g(i - 1, "v") + (g(i, "v") - g(i - 1, "v")) * (t - g(i - 1, "t")) / (g(i, "t") - g(i - 1, "t"));
    return g(k.size() - 1, "v");
}
}
#define NEAR(a, b, off) QVERIFY2(std::abs((a) - (b)) <= (off), qPrintable(QStringLiteral("%1, wanted %2").arg(a).arg(b)))

class TstObjectLinks : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    ObjectLinks m_links;

    QString made(const QString &name, double from, double to, const Place &where)
    {
        QMap<qint64, MaskStore::Frame> frames;
        for (int i = qRound(from * 10); i <= qRound(to * 10); ++i) {
            QImage g(500, 250, QImage::Format_Grayscale8);
            g.fill(0);
            const QRect r = where(i / 10.0);
            for (int y = r.top() / 2; !r.isEmpty() && y < (r.top() + r.height()) / 2; ++y) memset(g.scanLine(y) + r.left() / 2, 255, size_t(r.width() / 2));
            frames.insert(i * 100000, MaskStore::whole(g, kPicture));
        }
        const QString e = MaskStore::write(m_dir.filePath(name), {}, kPicture, 100000, frames);
        return e.isEmpty() ? name : "error " + e;
    }
    static QRect steady(double t) { return QRect(100 + qRound(t * 10) * 10, 200, 40, 40); }       // 100 pixels a second
    void object(const QStringList &files, bool fine = false)
    {
        QVariantList l;
        for (const QString &f : files) l << QVariantMap{{"file", f}};
        m_links.setObjects({QVariantMap{{"id", "o"}, {"media", "/m/a.mov"}, {"layers", l}, {"fine", fine}}});
    }
    QVariantMap follow(const QVariantMap &t, const QVariantList &clips, const QVariantMap &f, const QVariantMap &params = {}, double now = 0)
    {
        QVariantMap g{{"object", "o"}, {"even", 0}};
        g.insert(f);
        return m_links.follow(t, clips, g, params, now, 1000, 500, m_dir.path());
    }

private slots:
    void initTestCase() { QCOMPARE(made("a", 0, 8, steady), QString("a")); }

    void evenKeepsASteadyMovement()
    {
        QVector<double> t, v, shaken;
        for (int i = 0; i < 40; ++i) { t << i * 0.04; v << 5 + 3 * t.last(); shaken << v.last() + (i % 2 ? 1 : -1); }
        const auto a = ObjectLinks::even(t, v, 0.2), b = ObjectLinks::even(t, shaken, 0.2);
        for (int i = 0; i < 40; ++i) { NEAR(a[i], v[i], 1e-6); NEAR(b[i], v[i], 0.35); }
        QCOMPARE(ObjectLinks::even(t, shaken, 0), shaken);
    }
    void thinKeepsTheCorners()
    {
        QVector<ObjectLinks::Key> k;
        for (int i = 0; i <= 20; ++i) k << ObjectLinks::Key{double(i), i <= 10 ? 2.0 * i : 20.0};
        const auto r = ObjectLinks::thin(k, 0.1);
        QCOMPARE(r.size(), 3);
        QCOMPARE(r[1].t, 10.0);
    }
    void aLaterFileCounts()
    {
        QCOMPARE(made("b", 1, 2, [](double) { return QRect(600, 0, 40, 40); }), QString("b"));
        const auto s = ObjectLinks::motion({m_dir.filePath("a"), m_dir.filePath("b")}, 0.5, 2.5);
        QCOMPARE(s.size(), 21);
        for (const auto &o : s) NEAR(o.x, o.t > 0.95 && o.t < 2.05 ? 0.62 : (steady(o.t).left() + 20) / 1000.0, 0.002);
    }
    void itMovesWithTheObject()
    {
        object({"a"});
        const QVariantMap r = follow(title(10, 3), {clip(9, 6, 1)}, {{"at", 3.0}});      // timeline 11 = media 3
        const QVariantMap p = r.value("params").toMap();
        NEAR(r.value("at").toDouble(), 3.0, 0.01);
        for (double t : {0.0, 1.0, 2.0, 2.8}) { NEAR(at(p, "fposx", t), 100 * (t - 1), 1.0); NEAR(at(p, "fposy", t), 0.0, 1.0); }
        QCOMPARE(p.value("fwidth").toDouble(), 1000.0);
        // the title's own place counts, and the picture at `now` when none is chosen
        const QVariantMap q = follow(title(10, 3), {clip(9, 6, 1)}, {}, {{"fposx", 50}, {"fposy", 20}, {"fwidth", 1000}, {"fheight", 500}}, 12);
        NEAR(q.value("at").toDouble(), 4.0, 0.01);
        NEAR(at(q.value("params").toMap(), "fposx", 0), 50 - 200, 1.0);
        NEAR(at(q.value("params").toMap(), "fposy", 0), 20, 1.0);
    }
    void cutsGapsAndSpeed()
    {
        object({"a"});
        // two pieces of the recording under it, then nothing: it stays where it was last
        const QVariantList two{clip(0, 2, 0), clip(2, 2, 5)};
        QVariantMap p = follow(title(0, 6), two, {{"at", 0.0}}).value("params").toMap();
        NEAR(at(p, "fposx", 1.8), 180, 1.0);
        NEAR(at(p, "fposx", 1.95), 190, 1.0);
        NEAR(at(p, "fposx", 2.02), 502, 3.0);
        NEAR(at(p, "fposx", 3.5), 650, 1.0);
        NEAR(at(p, "fposx", 5.5), 690, 1.0);
        // twice as fast
        p = follow(title(0, 3), {clip(0, 3, 1, "V1", 2)}, {{"at", 1.0}}).value("params").toMap();
        NEAR(at(p, "fposx", 2), 400, 1.0);
        // the upper track is the one that is seen
        p = follow(title(0, 4), {clip(0, 4, 0), clip(1, 1, 4, "V2")}, {{"at", 0.0}}).value("params").toMap();
        NEAR(at(p, "fposx", 0.5), 50, 1.0);
        NEAR(at(p, "fposx", 1.5), 450, 1.0);
        NEAR(at(p, "fposx", 2.5), 250, 1.0);
    }
    void theClipIsTurned()
    {
        object({"a"});                                              // to the right, 100 pixels a second, at 100, 200 first
        const auto way = [&](const QString &effects) { return follow(title(0, 3), {clip(0, 3, 0, "V1", 1, effects)}, {{"at", 0.0}, {"even", 0}}).value("params").toMap(); };
        const QVariantMap f = way(R"([{"type":"flip","params":{"horizontal":true,"vertical":false}}])");
        NEAR(at(f, "fposx", 2), -200, 1.0);
        const QString node = R"([{"type":"grade","nodes":[{"id":"n1","type":"corrector","params":{"fx":[{"type":"rotate","params":{"angle":%1}}]%2}}]}])";
        const QVariantMap r = way(node.arg("90", ""));              // clockwise: right becomes down
        NEAR(at(r, "fposx", 2), 0, 1.0);
        NEAR(at(r, "fposy", 2), 200, 1.0);
        // only a part of the picture is turned: the recording stays
        NEAR(at(way(node.arg("90", R"(,"windows":[{"on":true}])")), "fposx", 2), 200, 1.0);
    }
    void aNodeInATurnedPicture()
    {
        const auto map = [](const QVariant &m, double x, double y) {
            const QVariantList l = m.toList();
            return QPointF(l[0].toDouble() * x + l[1].toDouble() * y, l[2].toDouble() * x + l[3].toDouble() * y);
        };
        const QVariantMap grade = QJsonDocument::fromJson(R"({"nodes":[{"id":"a","type":"corrector","params":{"fx":[{"type":"rotate","params":{"angle":90}}]}},
            {"id":"b","type":"corrector","params":{}},{"id":"c","type":"corrector","params":{"fx":[{"type":"flip","params":{}}]}}]})").object().toVariantMap();
        const QVariantList list{QVariantMap{{"type", "flip"}, {"params", QVariantMap{{"horizontal", false}, {"vertical", true}}}}};
        const QVariantMap b = m_links.turns(list, grade, "b", {0.0}, 1000, 500).first().toMap();
        // node b gets the turned picture: its right edge's middle is the recording's upper part, 500 pixels above the middle
        const QPointF p = map(b.value("before"), 0.5, 0);
        NEAR(p.x(), 0, 1e-9); NEAR(p.y(), -1, 1e-9);
        // after it both flips come
        const QPointF q = map(b.value("after"), 0.3, 0.2);
        NEAR(q.x(), -0.3, 1e-9); NEAR(q.y(), -0.2, 1e-9);
    }
    void outOfSightItStays()
    {
        QCOMPARE(made("gone", 0, 4, [](double t) { return t > 1.05 && t < 2.95 ? QRect() : steady(t); }), QString("gone"));
        object({"gone"});
        const QVariantMap p = follow(title(0, 4), {clip(0, 4, 0)}, {{"at", 0.0}}).value("params").toMap();
        NEAR(at(p, "fposx", 1.0), 100, 1.0);
        NEAR(at(p, "fposx", 2.0), 100, 1.0);
        NEAR(at(p, "fposx", 2.98), 100, 1.0);
        NEAR(at(p, "fposx", 3.0), 300, 1.0);
    }
    void theClipIsPlacedOrGrows()
    {
        object({"a"});
        const QString half = R"([{"type":"transform","params":{"fposx":100,"fposy":50,"fwidth":500,"fheight":250}}])";
        QVariantMap p = follow(title(0, 3), {clip(0, 3, 0, "V1", 1, half)}, {{"at", 0.0}}).value("params").toMap();
        NEAR(at(p, "fposx", 2), 100, 1.0);
        // the object gets twice as large around its middle: so does the title, and it keeps its distance in that size
        QCOMPARE(made("big", 0, 2, [](double t) { const int s = 40 + 4 * qRound(t * 5); return QRect(500 - s, 200 - s, 2 * s, 2 * s); }), QString("big"));
        object({"big"});
        p = follow(title(0, 2), {clip(0, 2, 0)}, {{"at", 0.0}, {"size", true}}).value("params").toMap();
        NEAR(at(p, "fwidth", 1.9), 1950, 60);
        NEAR(at(p, "fposx", 1.9) + at(p, "fwidth", 1.9) / 2, 500, 3.0);
    }
    void whyNot()
    {
        object({"a"});
        QVERIFY(follow(title(0, 2), {}, {}).value("why").toString().contains("not under"));
        QVERIFY(follow(title(0, 2), {clip(5, 2, 0)}, {}).value("why").toString().contains("not under"));
        QVERIFY(follow(title(0, 2), {clip(0, 2, 60)}, {}).value("why").toString().contains("not tracked"));
        QVERIFY(follow(title(0, 2), {clip(0, 2, 0)}, {{"object", "x"}}).value("why").toString().contains("not there"));
        object({});
        QVERIFY(follow(title(0, 2), {clip(0, 2, 0)}, {}).value("why").toString().contains("not tracked"));
    }
    void theFile()
    {
        QTemporaryDir d;
        const auto o = [](const char *id, const char *name) { return QJsonObject{{"id", id}, {"name", name}, {"media", "/a.mp4"}, {"layers", QJsonArray()}}; };
        const auto names = [](const QJsonArray &l) { QStringList n; for (const QJsonValue &v : l) n << v.toObject()["name"].toString(); return n.join(' '); };
        QSet<QString> one, two;
        QCOMPARE(ObjectFile::write(d.path(), {}, {}, &one), QString());
        QVERIFY(!QFile::exists(ObjectFile::path(d.path())));                    // nothing to say: no file
        QCOMPARE(ObjectFile::write(d.path(), {o("a", "A")}, {}, &one), QString());
        // two windows with projects of one folder: neither deletes what the other made
        QCOMPARE(ObjectFile::write(d.path(), {o("b", "B")}, {}, &two), QString());
        QCOMPARE(names(ObjectFile::read(d.path(), {}, true)), QString("B A"));
        QCOMPARE(ObjectFile::write(d.path(), {}, {}, &one), QString());         // its own it can
        QCOMPARE(names(ObjectFile::read(d.path(), {}, true)), QString("B"));
        QCOMPARE(names(ObjectFile::read(d.path(), {o("b", "old"), o("c", "C")}, true)), QString("B C"));
        // a tracking that was left: only with its file, only for the project that is opened
        const QJsonObject t{{"media", "/a.mp4"}, {"id", "b"}, {"file", "masks/000/x.gcsmask"}};
        QCOMPARE(ObjectFile::write(d.path(), {o("b", "B")}, t, &two), QString());
        const auto layers = [&](bool own) { return ObjectFile::read(d.path(), {}, own)[0].toObject()["layers"].toArray().size(); };
        QCOMPARE(layers(true), 0);
        QVERIFY(QDir(d.path()).mkpath("masks/000"));
        QFile m(d.path() + "/masks/000/x.gcsmask");
        QVERIFY(m.open(QIODevice::WriteOnly));
        QCOMPARE(layers(true), 1);
        QCOMPARE(layers(false), 0);
        // damaged: somebody who only looks leaves it alone
        QFile f(ObjectFile::path(d.path()));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.write("[") == 1);
        f.close();
        QString problem;
        QVERIFY(ObjectFile::read(d.path(), {}, false, &problem).isEmpty() && problem.isEmpty() && f.exists());
        QVERIFY(ObjectFile::read(d.path(), {}, true, &problem).isEmpty() && !problem.isEmpty() && !f.exists());
    }
    void aWholeList()
    {
        object({"a"}, true);
        const QString grade = R"([{"type":"grade","nodes":[{"id":"n1","params":{"objectMask":{"object":"o","grow":3}}},{"id":"n2","params":{"objectMask":{"object":"x"}}}]}])";
        QVariantMap t = title(0, 2);
        t.insert("effects", R"([{"type":"transform","params":{"fposx":5,"fposy":0,"fwidth":1000,"fheight":500},"follow":{"object":"o","at":0,"even":0}}])");
        const QVariantMap plainClip = clip(4, 1, 0, "V1", 1, R"([{"type":"fade"}])");
        const auto effect = [](const QVariant &c, int i = 0) { return QJsonDocument::fromJson(c.toMap().value("effects").toString().toUtf8()).array().at(i).toObject(); };
        QVariantList out = ObjectLinks::resolved({clip(0, 2, 0, "V1", 1, grade), t, plainClip}, 1000, 500, m_dir.path());
        const QJsonArray nodes = effect(out[0]).value("nodes").toArray();
        const QJsonObject m = nodes[0].toObject().value("params").toObject().value("objectMask").toObject();
        QCOMPARE(m.value("layers").toArray().at(0).toObject().value("file").toString(), QString("a"));
        QCOMPARE(m.value("fine").toBool(), true);
        QCOMPARE(m.value("grow").toInt(), 3);
        const QJsonObject none = nodes[1].toObject().value("params").toObject().value("objectMask").toObject();
        QVERIFY(none.value("layers").isArray() && none.value("layers").toArray().isEmpty());
        QVERIFY(!effect(out[1]).contains("follow"));
        QVERIFY(effect(out[1]).value("params").toObject().value("fposx").isObject());
        QCOMPARE(out[2].toMap(), plainClip);
        QCOMPARE(ObjectLinks::resolved(out, 1000, 500, m_dir.path()), out);            // once more changes nothing
        object({"a"});                                                                   // its fine edges are off: for every node
        QCOMPARE(effect(ObjectLinks::resolved({clip(0, 2, 0, "V1", 1, grade)}, 1000, 500, m_dir.path())[0]).value("nodes").toArray()[0].toObject().value("params").toObject()
                 .value("objectMask").toObject().value("fine").toBool(true), false);
        // the clips under it when their track is hidden, and one timeline inside another
        t.insert("under", QVariantList{clip(0, 2, 0)});
        out = ObjectLinks::resolved({QVariantMap{{"clipKind", "timeline"}, {"nestedClips", QVariantList{t}}}}, 1000, 500, m_dir.path());
        const QVariantMap in = out[0].toMap().value("nestedClips").toList().first().toMap();
        QVERIFY(!in.contains("under"));
        QVERIFY(!effect(in).contains("follow"));
    }
};
QTEST_GUILESS_MAIN(TstObjectLinks)
#include "tst_objectlinks.moc"
