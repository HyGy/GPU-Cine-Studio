// StabMath.h on a made-up ride: a camera that turns and jumps over a plane with far hills.
#include "core/stab/StabMath.h"

#include <QtTest>
#include <cmath>
#include <random>

using namespace Stab;

class TestStabMath : public QObject
{
    Q_OBJECT
    static constexpr int W = 960, H = 720, N = 60;
    static Lens lens() { return Lens(400, {.2, .01, 0, 0}, 480, 350); }
    static Vec turning(double t) { return {.02 * std::sin(t * .9) + .01 * std::sin(t * 2.1), .05 * std::sin(t * .12) + .015 * std::sin(t * 1.3), .01 * std::sin(t * 1.7)}; }
    static Vec placeAt(double t) { return {.01 * std::sin(t * .8), .05 * std::sin(t * 1.1), .12 * t}; }
    static void rotate(const Vec &r, bool back, Vec *v)
    {
        const double a = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z) * (back ? -1 : 1);
        if (std::abs(a) < 1e-12) return;
        const double l = std::abs(a), x = r.x / l, y = r.y / l, z = r.z / l, c = std::cos(a), s = std::sin(a), d = (x * v->x + y * v->y + z * v->z) * (1 - c);
        *v = {v->x * c + (y * v->z - z * v->y) * s + x * d, v->y * c + (z * v->x - x * v->z) * s + y * d, v->z * c + (x * v->y - y * v->x) * s + z * d};
    }
    // one over the distance along a ray of the world from `c`: the ground one height below, hills far away
    static double near(const Vec &v, const Vec &c) { return std::max(.004, v.y / (1 - c.y)); }
    static void see(const Lens &l, const Vec &world, const Vec &from, double s, double b, double ro, double *x, double *y)
    {
        double row = H / 2.;
        for (int i = 0; i < 12; ++i) {
            const double t = b + ro * row / H;
            const Vec c = placeAt(t);
            Vec v{world.x + s * (from.x - c.x), world.y + s * (from.y - c.y), world.z + s * (from.z - c.z)};
            rotate(turning(t), true, &v);
            l.point(v, x, y);
            row = std::clamp(*y, 0., double(H));
        }
    }
    static std::vector<Match> ride(double ro, Depth *d)
    {
        const Lens l = lens();
        std::vector<Match> m;
        std::mt19937 g(1);
        std::normal_distribution<double> noise(0, .1);
        d->w = W / d->cell;
        d->h = H / d->cell;
        for (int a = 0; a < N; ++a) {
            std::vector<float> v;
            for (int y = 0; y < d->h; ++y) for (int x = 0; x < d->w; ++x) {
                const double px = x * d->cell + 3.5, py = y * d->cell + 3.5, t = a + ro * py / H;
                const Vec r = l.ray(px, py);
                Vec w = r;
                rotate(turning(t), false, &w);
                v.push_back(float(near(w, placeAt(t)) / r.z * 3));        // (a depth model's unit is its own)
            }
            d->of.push_back(v);
            for (int b = a + 1; b <= a + 2 && b < N; ++b)
                for (int y = 12; y < H; y += 32) for (int x = 12; x < W; x += 32) {
                    const double t = a + ro * y / H;
                    Vec w = l.ray(x, y);
                    rotate(turning(t), false, &w);
                    double X, Y;
                    see(l, w, placeAt(t), near(w, placeAt(t)), b, ro, &X, &Y);
                    if (g() % 12 == 0) { X += double(g() % 80) - 40; Y += double(g() % 80) - 40; }       // something that moves by itself
                    if (X >= 0 && Y >= 0 && X < W && Y < H) m.push_back({float(x), float(y), float(X + noise(g)), float(Y + noise(g)), a, b});
                }
        }
        return m;
    }

private slots:
    void lensGoesThereAndBack()
    {
        const Lens l = lens();
        for (int y = 0; y < H; y += 90) for (int x = 0; x < W; x += 80) {
            double u, v;
            l.point(l.ray(x, y), &u, &v);
            QVERIFY2(std::hypot(u - x, v - y) < .02, qPrintable(QStringLiteral("%1 %2 -> %3 %4").arg(x).arg(y).arg(u).arg(v)));
        }
    }
    void findsTheReadoutAndTheWay()
    {
        Motion m;
        m.pictures = N; m.width = W; m.height = H;
        m.lens = lens();
        const std::vector<Match> l = ride(.6, &m.depth);
        const auto never = [] { return false; };
        m.readout = findReadout(l, N, W, H, &m.lens, false, never);
        QVERIFY2(std::abs(m.readout - .6) < .08, qPrintable(QString::number(m.readout)));
        scaleDepth(&m.depth, m.lens, W, H);
        double left = 9;
        QVERIFY(solve(&m, l, &left, never, [](double) {}));
        QVERIFY2(left < .3, qPrintable(QString::number(left)));
        // the turning from one picture to the next, against what it was
        double wrong = 0;
        for (int i = 1; i < N - 1; ++i) {
            const Quat &a = m.turn[size_t(i * kKnots)], &b = m.turn[size_t((i + 1) * kKnots)];
            const Vec p = turning(i), q = turning(i + 1);
            const double y = 2 * (a.w * b.y - a.y * b.w + a.z * b.x - a.x * b.z);
            wrong = std::max(wrong, std::abs(y - (q.y - p.y)));
        }
        QVERIFY2(wrong < .004, qPrintable(QString::number(wrong)));

        // the new way is calm, and the edge is not seen
        Way way;
        Wish wish;
        QVERIFY(smooth(m, wish, 16 / 9., &way, never));
        QCOMPARE(way.empty, 0);
        QCOMPARE(int(way.turn.size()), N);
        double was = 0, is = 0;
        for (int i = 2; i < N; ++i) {
            const auto bend = [&](const auto &at) { return std::abs(at(i).x - 2 * at(i - 1).x + at(i - 2).x); };
            was += bend([&](int k) { return m.turn[size_t(k * kKnots)]; });
            is += bend([&](int k) { return way.turn[size_t(k)]; });
        }
        QVERIFY2(is < was / 20, qPrintable(QStringLiteral("%1 %2").arg(was).arg(is)));
        // no zoom at all: it must say so
        wish.zoom = 1;
        QVERIFY(smooth(m, wish, 4 / 3., &way, never));
        QVERIFY(way.tight > N / 2);
        // stopped
        QVERIFY(!smooth(m, wish, 4 / 3., &way, [] { return true; }));
    }
    void findsAnUnknownLens()
    {
        Depth d;
        const std::vector<Match> l = ride(.3, &d);
        Lens found;
        const double ro = findReadout(l, N, W, H, &found, true, [] { return false; });
        QVERIFY2(std::abs(ro - .3) < .15 && std::abs(found.f() - 400) < 60, qPrintable(QStringLiteral("%1 %2").arg(ro).arg(found.f())));
    }
    void tooLittleToSee()
    {
        Motion m;
        m.pictures = 10; m.width = W; m.height = H;
        m.depth.w = m.depth.h = 10;
        m.depth.of.assign(10, std::vector<float>(100, .1f));
        double left = 0;
        QVERIFY(!solve(&m, {}, &left, [] { return false; }, [](double) {}));
    }
    void drawsWhatTheMapSays()
    {
        constexpr int w = 64, h = 48, S = 16;
        std::vector<uint8_t> from(w * h * 4), to(w * h * 4);
        for (int i = 0; i < w * h * 4; ++i) from[size_t(i)] = uint8_t(i % 4 == 3 ? 255 : (i / 4 % w) * 3 + i % 4);
        std::vector<float> same, away;
        for (int y = 0; y < h / S + 2; ++y) for (int x = 0; x < w / S + 2; ++x) { same.push_back(float(x * S)); same.push_back(float(y * S)); away.push_back(-500); away.push_back(0); }
        draw(from.data(), w, h, w * 4, to.data(), w, h, w * 4, same, S, 1, 2);
        int most = 0;
        for (size_t i = 0; i < to.size(); ++i) most = std::max(most, std::abs(int(to[i]) - int(from[i])));
        QVERIFY2(most <= 1, qPrintable(QString::number(most)));
        draw(from.data(), w, h, w * 4, to.data(), w, h, w * 4, away, S, 1, 2);
        QCOMPARE(int(to[100 * 4]), 0);
    }
};

QTEST_APPLESS_MAIN(TestStabMath)
#include "tst_stabmath.moc"
