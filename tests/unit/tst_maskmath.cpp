#include "core/ml/MaskMath.h"
#include "core/ml/MaskStore.h"

#include <QtTest>

using namespace MaskMath;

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
        const int t = s.beginTrack(pic, 0);
        s.put(t, 1000000, {c, 256, qCompress(in, 1), true}, -1);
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
        const auto run = [&s](int base, std::initializer_list<int> ms) {
            const int t = s.beginTrack({100, 50}, base);
            qint64 before = -1;
            for (const int m : ms) { s.put(t, m * 1000, {{0, 0, 100, 100}, 2, {}, true}, before); before = m * 1000; }
            return t;
        };
        const int a = run(0, {1000, 1040, 1080, 1120, 1160});
        const auto at = [&s](int t, double x) { return s.nameAt(t, x).section('-', 1).toInt() / 1000; };
        QCOMPARE(at(a, 1.0), 1000);
        QCOMPARE(at(a, 1.0399), 1040);                                  // rounded
        QCOMPARE(at(a, 1.079), 1080);
        QCOMPARE(at(a, 1.07), 1040);
        QCOMPARE(at(a, 0.98), 1000);                                    // the same picture, a bit before the playhead
        QVERIFY(s.nameAt(a, 0.9).isEmpty() && s.nameAt(a, 1.25).isEmpty() && s.nameAt(77, 1.0).isEmpty());
        const int b = run(a, {1100, 1060, 1020});                       // backwards, over a part of it
        QCOMPARE(s.frames(b), 6);                                       // 1000 1020 1060 1100 1120 1160
        QCOMPARE(at(b, 1.05), 1020);
        QCOMPARE(s.frames(a), 5);                                       // the old one is as it was
        const int c = run(b, {3000, 3040});
        const QList<QPointF> r = s.ranges(c);
        QCOMPARE(r.size(), 2);
        QVERIFY(std::abs(r[0].x() - 1.0) < 1e-6 && std::abs(r[0].y() - 1.2) < 1e-6 && std::abs(r[1].x() - 3.0) < 1e-6);
        s.dropTrack(a);
        QVERIFY(s.ranges(a).isEmpty() && !s.nameAt(b, 1.12).isEmpty());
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
