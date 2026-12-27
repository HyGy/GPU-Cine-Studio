// The window tracker's maths (src/core/TrackMath.h): a textured patch moves over
// another texture in a known way.
#include "core/TrackMath.h"

#include <QtTest>
#include <cmath>

using namespace TrackMath;

namespace {
constexpr int W = 480, H = 270;

// smooth noise, the same at every call
double noise(double x, double y, unsigned seed)
{
    const auto v = [seed](int i, int j) {
        unsigned n = unsigned(i) * 374761393u + unsigned(j) * 668265263u + seed * 1442695041u;
        n = (n ^ (n >> 13)) * 1274126177u;
        return double((n ^ (n >> 16)) & 0xffff) / 65535.0;
    };
    const int i = int(std::floor(x)), j = int(std::floor(y));
    double fx = x - i, fy = y - j;
    fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
    return (v(i, j) * (1 - fx) + v(i + 1, j) * fx) * (1 - fy) + (v(i, j + 1) * (1 - fx) + v(i + 1, j + 1) * fx) * fy;
}

// A round patch (centre 0, 0, radius r) moved by m; background still.
Gray picture(const Move &m, double r, double contrast = 200, int coverTo = 0)
{
    Gray g;
    g.w = W; g.h = H;
    g.p.resize(W * H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const Pt p = m.undo({x + 0.0, y + 0.0});
            const double v = x < coverTo ? noise(x / 9.0, y / 9.0, 3) : std::hypot(p.x, p.y) < r ? noise(p.x / 6 + 100, p.y / 6 + 100, 1) : noise(x / 11.0, y / 11.0, 2);
            g.p[size_t(y * W + x)] = float(25 + contrast * v);
        }
    return g;
}

std::vector<Pt> ring(double cx, double cy, double r)
{
    std::vector<Pt> o;
    for (int i = 0; i < 24; ++i) o.push_back({cx + r * std::cos(i * M_PI / 12), cy + r * std::sin(i * M_PI / 12)});
    return o;
}

Move path(int f)
{
    Move m;
    m.x = 120 + 2.2 * f;
    m.y = 130 + 25 * std::sin(f / 15.0);
    m.scale = 1 + 0.006 * f;
    m.angle = 0.25 * std::sin(f / 25.0);
    return m;
}
} // namespace

class TestTrackMath : public QObject
{
    Q_OBJECT
private slots:
    void moveAndBack()
    {
        const Move m{12, -7, 1.4, 0.3};
        const Pt q = m.undo(m.apply({31, 17}));
        QVERIFY(std::hypot(q.x - 31, q.y - 17) < 1e-9);
    }

    void followsMoveZoomTurn()
    {
        Tracker t;
        QVERIFY(t.start(picture(path(0), 45), ring(path(0).x, path(0).y, 40), {}));
        const Pt c{path(0).x, path(0).y};
        for (int f = 1; f <= 90; ++f) {
            QVERIFY2(t.next(picture(path(f), 45)), qPrintable(QString::number(f)));
            const Pt p = t.move().apply(c);
            const double off = std::hypot(p.x - path(f).x, p.y - path(f).y);
            QVERIFY2(off < 1.5, qPrintable(QStringLiteral("frame %1: %2 px").arg(f).arg(off)));
            QVERIFY2(std::fabs(t.move().scale / path(f).scale - 1) < 0.03, qPrintable(QStringLiteral("%1: %2").arg(f).arg(t.move().scale)));
            QVERIFY2(std::fabs(t.move().angle - path(f).angle) < 0.03, qPrintable(QStringLiteral("%1: %2").arg(f).arg(t.move().angle)));
        }
    }

    void onlyPosition()
    {
        Tracker t;
        QVERIFY(t.start(picture(path(0), 45), ring(path(0).x, path(0).y, 40), {false, false, 150}));
        for (int f = 1; f <= 10; ++f) QVERIFY(t.next(picture(path(f), 45)));
        QCOMPARE(t.move().scale, 1.0);
        QCOMPARE(t.move().angle, 0.0);
        const Pt p = t.move().apply({path(0).x, path(0).y});
        QVERIFY(std::hypot(p.x - path(10).x, p.y - path(10).y) < 1.5);
    }

    void partlyCovered()               // something still comes in front of a third of it
    {
        Tracker t;
        QVERIFY(t.start(picture(path(0), 45), ring(path(0).x, path(0).y, 40), {}));
        for (int f = 1; f <= 20; ++f) QVERIFY(t.next(picture(path(f), 45, 200, int(path(f).x) - 15)));
        const Pt p = t.move().apply({path(0).x, path(0).y});
        QVERIFY2(std::hypot(p.x - path(20).x, p.y - path(20).y) < 2.5, qPrintable(QString::number(std::hypot(p.x - path(20).x, p.y - path(20).y))));
    }

    void nothingToFollow()
    {
        Tracker t;
        QVERIFY(!t.start(picture(path(0), 45, 0), ring(120, 130, 40), {}));
    }

    void lostStaysAtTheLastPlace()
    {
        Tracker t;
        QVERIFY(t.start(picture(path(0), 45), ring(path(0).x, path(0).y, 40), {}));
        QVERIFY(t.next(picture(path(1), 45)));
        const Move m = t.move();
        Gray cut = picture(path(1), 0);      // another shot
        for (float &v : cut.p) v = 255 - v;
        std::rotate(cut.p.begin(), cut.p.begin() + W * 97 + 131, cut.p.end());
        QVERIFY(!t.next(cut));
        QCOMPARE(t.move().x, m.x);
    }
};

QTEST_APPLESS_MAIN(TestTrackMath)
#include "tst_trackmath.moc"
