#include "core/ml/MaskMath.h"
#include "core/ml/MaskStore.h"

#include <QtTest>
#include <QTemporaryDir>
#include "core/gl/gstobjectmask.h"

using namespace MaskMath;
using Frame = MaskStore::Frame;

namespace {
Mask disc(int w, int h, double cx, double cy, double r)
{
    Mask m{w, h, std::vector<float>(size_t(w) * size_t(h))};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) m.v[size_t(y) * w + x] = std::hypot(x + 0.5 - cx, y + 0.5 - cy) < r ? 9.f : -9.f;
    return m;
}
const float kZero[3] = {0, 0, 0}, kOne[3] = {1, 1, 1};
}

class TestMaskMath : public QObject
{
    Q_OBJECT
private slots:
    // a square that goes with the object, and a mask cut out by it and put back
    void following()
    {
        const QSize pic(1920, 1080);
        const Mask m = disc(1280, 720, 400, 300, 60);                  // 600, 450, r 90 in the picture
        const Cut c = around(m, pic, {});
        const QByteArray in = cutOut(gray(m), c, pic, 256);
        const Cut same = follow(in, 256, c, pic);
        QVERIFY(std::abs(same.x + same.w / 2 - 600) < 3 && std::abs(same.y + same.h / 2 - 450) < 3 && same.w == c.w);
        const Cut off{c.x + 80, c.y - 40, c.w, c.h};                    // the object is not in the middle any more
        const Cut to = follow(cutOut(gray(m), off, pic, 256), 256, off, pic);
        QVERIFY(std::abs(to.x + to.w / 2 - 600) < 3 && std::abs(to.y + to.h / 2 - 450) < 3);
        const Cut big = follow(QByteArray(256 * 256, char(255)), 256, c, pic);
        QVERIFY(big.w > c.w * 1.3 && big.w <= 1920);
        QVERIFY(follow(QByteArray(256 * 256, '\0'), 256, c, pic).isNull());
        const Cut w = wider(c, pic);
        QVERIFY(w.w > c.w && std::abs(w.x + w.w / 2 - c.x - c.w / 2) < 1e-6 && wider({0, 0, 1920, 1920}, pic).w == 1920);

        MaskStore s;
        const int t = s.beginTrack(pic);
        s.put(t, 1000000, {c, 256, 256, qCompress(in, 1), true}, -1);
        const Mask back = fromGray(s.gray(s.nameAt(t, 1.0)));
        int wrong = 0;
        for (int y = 0; y < 720; ++y) for (int x = 0; x < 1280; ++x) wrong += back.at(x, y) != m.at(x, y);
        QVERIFY2(wrong < 300, qPrintable(QString::number(wrong)));       // of 11300: the edge, half a pixel
    }
    void joined()
    {
        Mask a = disc(100, 60, 30, 30, 10);
        const int one = a.area();
        join(&a, disc(100, 60, 70, 30, 10));
        QVERIFY(a.at(30, 30) && a.at(70, 30) && !a.at(50, 30) && a.area() == 2 * one);
    }
    // which picture of a track counts at a time; a new track over an old one
    void tracks()
    {
        MaskStore s;
        const Frame one{{0, 0, 100, 100}, 2, 2, {}, true};
        const auto run = [&](int t, std::initializer_list<int> ms) {
            qint64 before = -1;
            for (const int m : ms) { s.put(t, m * 1000, one, before); before = m * 1000; }
            return t;
        };
        const int a = run(s.beginTrack({100, 50}), {1000, 1040, 1080, 1120, 1160});
        const auto at = [&s](int t, double x) { return s.nameAt(t, x).section('#', 1).toInt() / 1000; };
        QCOMPARE(at(a, 1.0), 1000);
        QCOMPARE(at(a, 1.0399), 1040);                                  // rounded
        QCOMPARE(at(a, 1.079), 1080);
        QCOMPARE(at(a, 1.075), 1040);                                   // the frame that has begun is the one that is shown
        QCOMPARE(at(a, 0.98), 1000);
        QVERIFY(s.nameAt(a, 0.9).isEmpty() && s.nameAt(a, 1.25).isEmpty() && s.nameAt(77, 1.0).isEmpty());
        run(a, {1100, 1060, 1020});                                     // backwards, over a part of it
        QCOMPARE(s.frames(a), 6);                                       // 1000 1020 1060 1100 1120 1160
        QCOMPARE(at(a, 1.03), 1020);
        QCOMPARE(s.ranges(a).size(), 1);
        s.dropTrack(a);
        QVERIFY(s.ranges(a).isEmpty());
    }
    void files()
    {
        QTemporaryDir dir, copy;
        MaskStore s;
        QVERIFY(s.path(s.newFile(QStringLiteral("a.mp4"))).isEmpty());  // no project yet
        s.setDir(dir.path());
        QVERIFY(s.path(QStringLiteral("../x")).isEmpty() && s.path(QStringLiteral("masks/../../x")).isEmpty() && s.path(QStringLiteral("/etc/passwd")).isEmpty());
        const QString track = s.newFile(QStringLiteral("/m/Árvíz tűrő.mp4")), click = s.newFile(QStringLiteral("/m/Árvíz tűrő.mp4"));
        QVERIFY(track != click && track.startsWith(QStringLiteral("masks/000/Árvíz_tűrő_")));
        const auto grey = [](uchar v) { return qCompress(QByteArray(64 * 64, char(v)), 1); };
        const int t = s.beginTrack({200, 100});
        qint64 before = -1;
        for (int i = 0; i < 5; ++i) { const qint64 us = 1000000 + i * 40000; s.put(t, us, {{50, 0, 100, 100}, 64, 64, grey(uchar(200 + i)), i != 4}, before); before = us; }
        QCOMPARE(s.save(t, s.path(track), QStringLiteral("Árvíz tűrő.mp4")), QString());
        s.dropTrack(t);
        QCOMPARE(MaskStore::write(s.path(click), {}, {200, 100}, 40000, {{1080000, {{0, 0, 200, 100}, 64, 64, grey(90), true}}}), QString());
        const QStringList both{track, click};
        QCOMPARE(s.nameAt(both, 1.04), track + QStringLiteral("#1040000"));
        QCOMPARE(s.nameAt(both, 1.08), click + QStringLiteral("#1080000"));     // the later file counts, for its frame only
        QCOMPARE(s.nameAt(both, 1.12), track + QStringLiteral("#1120000"));
        QCOMPARE(s.nameAt({track, QStringLiteral("masks/000/none.gcsmask")}, 1.08), track + QStringLiteral("#1080000"));
        QVERIFY(s.nameAt(both, 0.9).isEmpty() && s.nameAt(both, 1.3).isEmpty());
        QCOMPARE(s.ranges(both).size(), 1);
        QVERIFY(std::abs(s.ranges(both)[0].x() - 1.0) < 1e-6 && std::abs(s.ranges(both)[0].y() - 1.2) < 1e-6);
        // tracked on from the middle: the other file's frame counts for itself, not for the ones beside it
        const QString later = s.newFile(QStringLiteral("a.mp4"));
        QCOMPARE(MaskStore::write(s.path(later), {}, {200, 100}, 40000, {{1080000, {{0, 0, 200, 100}, 64, 64, grey(90), true}}, {1120000, {{0, 0, 200, 100}, 64, 64, grey(91), true}}}), QString());
        for (const auto &[t, us] : {std::pair{1.04, 1040000}, {1.0799, 1080000}, {1.075, 1040000}, {1.08, 1080000}, {1.12, 1120000}, {1.16, 1160000}})
            QCOMPARE(s.nameAt({track, later}, t), (us == 1080000 || us == 1120000 ? later : track) + QLatin1Char('#') + QString::number(us));
        QCOMPARE(s.nameAt({later}, 1.05), later + QStringLiteral("#1080000"));      // alone, a bit early: still that one
        QVERIFY(QFile::remove(s.path(later)));
        const QImage g = s.gray(s.nameAt(both, 1.04));
        QCOMPARE(g.size(), QSize(200, 100));
        QVERIFY(std::abs(qGray(g.pixel(100, 50)) - 201) < 2 && qGray(g.pixel(20, 50)) == 0);
        QCOMPARE(s.files().size(), 2);
        QCOMPARE(s.files()[0].toMap()[QStringLiteral("name")].toString().size() + s.files()[1].toMap()[QStringLiteral("name")].toString().size(), 14);
        QVERIFY(s.copyTo(copy.path()));
        QVERIFY(s.path(track).startsWith(copy.path()) && s.has(track) && s.has(click));
        // damaged ones are no masks, and nothing worse
        QFile f(s.path(track));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray good = f.readAll();
        f.close();
        for (const auto &[pos, len] : {std::pair{0, 0}, {20, 4}, {16, 4}, {80, 8}, {88, 8}, {72, 4}, {64, 8}, {int(good.size()) - 30, 20}}) {
            QByteArray d = good;
            if (len) d.replace(pos, len, QByteArray(len, '\xff')); else d.truncate(100);
            const QString bad = s.newFile(QStringLiteral("bad"));
            QFile o(s.path(bad));
            QVERIFY(o.open(QIODevice::WriteOnly) && o.write(d) == d.size());
            o.close();
            for (int i = 0; i < 5; ++i) s.gray(s.nameAt({bad}, 1.0 + i * 0.04));
        }
    }
    void edges()
    {
        // a disc of 300 pixels across in a 4K picture, its mask 64 x 64 over a square of 640
        const int n = 64;
        QByteArray m(n * n, 0);
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) if (std::hypot(x + .5 - 32, y + .5 - 32) < 15) m[y * n + x] = char(255);
        const EdgeArea a = edgeArea(m, n, n, {1000, 500, 640, 640}, {3840, 2160});
        QCOMPARE(QSize(a.w, a.h), QSize(int(a.cut.w), int(a.cut.h)));           // at the picture's own size
        QVERIFY(a.cut.w > 320 && a.cut.w < 440 && a.cut.x > 1000 && a.cut.x < 1170);
        const auto at = [&](double x, double y) { return a.known[size_t(y - a.cut.y) * size_t(a.w) + size_t(x - a.cut.x)]; };
        QCOMPARE(at(1320, 820), 1.f);
        QCOMPARE(at(1320 + 130, 820), 1.f);
        QCOMPARE(at(1320 + 150, 820), 0.5f);
        QCOMPARE(at(1320, 820 - 150), 0.5f);
        QCOMPARE(at(1320 + 170, 820), 0.f);
        QCOMPARE(edgeTiles(a).size(), 1);
        // it leaves the picture: what is at the picture's edge is no edge of the object
        const EdgeArea b = edgeArea(QByteArray(n * n, char(255)), n, n, {-100, 300, 1200, 1200}, {3840, 2160});
        QCOMPARE(b.cut.x, 0.0);
        QCOMPARE(b.known[size_t(b.h / 2) * size_t(b.w)], 1.f);
        // large: made smaller; every place that is asked about is in a tile, the inside is in none
        const EdgeArea c = edgeArea(m, n, n, {0, 0, 7000, 7000}, {7680, 7680});
        QCOMPARE(std::max(c.w, c.h), 2048);
        std::vector<char> in(c.known.size(), 0);
        const QList<QPoint> tiles = edgeTiles(c);
        for (const QPoint &t : tiles) {
            QVERIFY(t.x() >= 0 && t.y() >= 0 && t.x() + kEdgeTile <= c.w && t.y() + kEdgeTile <= c.h);
            for (int y = 0; y < kEdgeTile; ++y) for (int x = 0; x < kEdgeTile; ++x) in[size_t(t.y() + y) * size_t(c.w) + size_t(t.x() + x)] = 1;
        }
        for (size_t i = 0; i < in.size(); ++i) QVERIFY(in[i] || c.known[i] != 0.5f);
        QVERIFY(tiles.size() < 25);
        QVERIFY(edgeTiles(edgeArea(QByteArray(n * n, 0), n, n, {0, 0, 100, 100}, {100, 100})).isEmpty());
    }
    void fineField()
    {
        // the same disc on 401 and on 1605 places a side: grown and softened alike (the finer one is made smaller on the way)
        const auto field = [](int n, double grow, double soft) {
            auto *v = static_cast<guint8 *>(g_malloc(gsize(n) * n));
            for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x)
                v[y * n + x] = guint8(255 * std::clamp((0.3 * n - std::hypot(x + .5 - n * .45, y + .5 - n * .5)) + .5, 0.0, 1.0));
            const GccObjEntry e{0, 400, 0, 1080, 1080, guint32(n), guint32(n), 0, 1, 0};
            return gcc_obj_field_new(v, &e, 1920, 1080, grow, soft);
        };
        for (const auto &[grow, soft] : {std::pair{0., 60.}, {0., 20.}, {30., 0.}, {-30., 0.}, {40., 50.}, {-9., 30.}, {3., 90.}}) {
            GccObjField *a = field(401, grow, soft), *b = field(1605, grow, soft);
            double worst = 0;
            // (without softness the edges themselves are as sharp as their masks: beside them)
            for (int y = 0; y < 200; ++y) for (int x = 0; x < 300; ++x) {
                const float u = (x + .5f) / 300, v = (y + .5f) / 200;
                if (soft == 0 && std::abs(std::hypot(u * 1920 - 400 - 486, v * 1080 - 540) - 324 - grow * 1.08) < 6) continue;
                worst = std::max(worst, double(std::abs(gcc_obj_field_at(a, u, v) - gcc_obj_field_at(b, u, v))));
            }
            gcc_obj_field_unref(a);
            gcc_obj_field_unref(b);
            QVERIFY2(worst < 0.1,                         // (the coarse one blurs by whole places)
                qPrintable(QStringLiteral("grow %1 soft %2: %3").arg(grow).arg(soft).arg(worst)));
        }
    }
    void colours()
    {
        QImage p(64, 32, QImage::Format_RGB32);
        p.fill(QColor(255, 102, 0));
        const float mean[3] = {0.5f, 0, 0}, dev[3] = {0.5f, 1, 1};
        const QByteArray b = pixels(p, {0, 0, 64, 32}, 16, mean, dev);
        QCOMPARE(b.size(), 16 * 16 * 3 * 4);
        const float *v = reinterpret_cast<const float *>(b.constData());
        QVERIFY(std::abs(v[0] - 1.f) < 1e-4 && std::abs(v[256] - 0.4f) < 1e-4 && std::abs(v[512]) < 1e-4);
        QVERIFY(std::abs(v[255] - 1.f) < 1e-4);
    }
    // cuts far over every edge: black there, nothing read outside
    void overTheEdge()
    {
        QImage p(40, 30, QImage::Format_RGB32);
        p.fill(Qt::white);
        for (const Cut c : {Cut{-60, -60, 100, 100}, Cut{20, 10, 100, 100}, Cut{-30, 25, 100, 100}, Cut{100, 100, 50, 50}, Cut{-10, -10, 8, 8}, Cut{35, 25, 8, 8}}) {
            const QByteArray b = pixels(p, c, 32, kZero, kOne);
            const float *v = reinterpret_cast<const float *>(b.constData());
            for (int i = 0; i < 32 * 32 * 3; ++i) QVERIFY(v[i] > -1e-3f && v[i] < 1.001f);
        }
        const QByteArray b = pixels(p, {-20, -20, 40, 40}, 32, kZero, kOne);
        const float *v = reinterpret_cast<const float *>(b.constData());
        QVERIFY(v[0] == 0 && v[31 * 32 + 31] > 0.99f);
    }
    void thereAndBack()
    {
        const int n = 64;
        std::vector<float> v(size_t(n) * n);
        for (int y = 0; y < n; ++y) for (int x = 0; x < n; ++x) v[size_t(y) * n + x] = std::hypot(x + 0.5 - 32, y + 0.5 - 32) < 16 ? 5 : -5;
        const Mask m = place(v.data(), n, {1000, 500, 400, 400}, {3840, 2160});
        QCOMPARE(QSize(m.w, m.h), QSize(1280, 720));
        QVERIFY(m.at(400, 233));                                  // the middle of the cut
        QVERIFY(!m.at(350, 233) && !m.at(0, 0) && m.v[0] == -20.f);
        QVERIFY(std::abs(m.area() - M_PI * 33.3 * 33.3) < 150);
    }
    void around_()
    {
        const Mask m = disc(960, 540, 480, 270, 50);
        const Cut c = around(m, {1920, 1080}, {});
        QVERIFY(std::abs(c.x + c.w / 2 - 960) < 3 && std::abs(c.y + c.h / 2 - 540) < 3);
        QVERIFY(c.w == c.h && c.w > 480 && c.w < 560);
        const Cut same = around(disc(960, 540, 490, 270, 52), {1920, 1080}, c);     // a little moved: the same cut
        QCOMPARE(same.x, c.x);
        QVERIFY(around(disc(960, 540, 700, 270, 50), {1920, 1080}, c).x != c.x);
        QVERIFY(around(disc(960, 540, 480, 270, 0), {1920, 1080}, c).isNull());
        QCOMPARE(around(disc(960, 540, 480, 270, 260), {1920, 1080}, {}).w, 1920.0);
    }
    void takingAPartAway()
    {
        const Mask body = disc(200, 200, 100, 100, 60), before = body;
        const Click plus{0.35, 0.5, true}, minus{0.6, 0.5, false};
        const Mask hole = [&] { Mask m = body; cutAway(&m, disc(200, 200, 120, 100, 8)); return m; }();
        QVERIFY(heedsClick(hole, before, minus));
        QVERIFY(!heedsClick(body, before, minus));                               // still in
        QVERIFY(!heedsClick(disc(200, 200, 70, 100, 20), before, minus));        // too much gone with it
        // the parts: the whole thing; one with the + in it; two real ones; one somewhere else
        const QList<Mask> parts{body, disc(200, 200, 100, 100, 40), disc(200, 200, 125, 100, 20), disc(200, 200, 120, 100, 6), disc(200, 200, 20, 20, 9)};
        QCOMPARE(partToCut(parts, {0.9f, 0.8f, 0.5f, 0.3f, 1.f}, before, {plus, minus}), 2);
        QCOMPARE(partToCut(parts, {0.9f, 0.8f, 0.3f, 0.5f, 1.f}, before, {plus, minus}), 3);
        QCOMPARE(partToCut({body}, {0.9f}, before, {plus, minus}), -1);
        QCOMPARE(partToCut(parts, {}, before, {plus, minus}), -1);
        // the thin rest along the edge goes too, a big rest stays
        Mask m = body;
        cutAway(&m, disc(200, 200, 100, 100, 58.5));
        QCOMPARE(m.area(), 0);
        m = body;
        cutAway(&m, disc(200, 200, 160, 100, 50));
        QVERIFY(m.at(60, 100) && !m.at(130, 100) && m.area() > body.area() / 2);
    }
    void corners_()
    {
        const Mask m = disc(320, 180, 160, 90, 40);
        const QList<QPointF> c = corners(m);
        QVERIFY(std::abs(c[0].x() * 320 - 120) < 2 && std::abs(c[1].y() * 180 - 130) < 2);
    }
    void whichAnswer()
    {
        const Mask before = disc(320, 180, 100, 90, 30), more = disc(320, 180, 110, 90, 45), other = disc(320, 180, 250, 90, 40), less = disc(320, 180, 95, 90, 25);
        const QList<Click> add{{100 / 320., 0.5, true}, {140 / 320., 0.5, true}}, off{{100 / 320., 0.5, true}, {126 / 320., 0.5, false}};
        QVERIFY(score(more, add, before) > score(before, add, before));           // the further click is in it
        QVERIFY(score(more, add, before) > score(other, add, before));
        QVERIFY(score(less, off, before) > score(before, off, before));
        QVERIFY(score(less, off, before) > score(other, off, before));
        QVERIFY(score(before, {add[0]}, before, true) > score(more, {add[0]}, before, true));    // looked for: not a bigger one
    }
    void finishing()
    {
        const Mask m = disc(320, 200, 160, 100, 40);
        const QImage g = gray(m);
        MaskStore store;
        const QString name = QString::number(store.add(g));
        const auto overlay = [&](const QImage &, double grow, double soft, bool invert) { return store.overlay(name, grow, soft, invert); };
        const auto count = [](const QImage &i) { int n = 0; for (int y = 0; y < i.height(); ++y) for (int x = 0; x < i.width(); ++x) n += qAlpha(i.pixel(x, y)) > 57; return n; };
        const double plain = count(overlay(g, 0, 0, false)), bigger = count(overlay(g, 50, 0, false)), smaller = count(overlay(g, -50, 0, false));
        QVERIFY(std::abs(plain - M_PI * 1600) < 80);
        QVERIFY(std::abs(bigger - M_PI * 2500) < 160);            // 50/1000 of 200 = 10 pixels
        QVERIFY(std::abs(smaller - M_PI * 900) < 160);
        QCOMPARE(qAlpha(overlay(g, 0, 0, true).pixel(5, 5)), 115);
        QCOMPARE(qAlpha(overlay(g, 0, 0, false).pixel(5, 5)), 0);
        const int edge = qAlpha(overlay(g, 0, 100, false).pixel(160 + 43, 100));
        QVERIFY(edge > 5 && edge < 60);                           // soft outside the old edge
    }
};

QTEST_GUILESS_MAIN(TestMaskMath)
#include "tst_maskmath.moc"
