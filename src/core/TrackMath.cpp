#include "TrackMath.h"

#include <algorithm>
#include <cmath>

namespace TrackMath {

namespace {

constexpr int kHalf = 7;                 // the patch compared around a point: 15 x 15
constexpr double kInlier = 1.5;          // pixels
constexpr size_t kMinPoints = 5;

bool inside(const std::vector<Pt> &poly, double x, double y)
{
    bool in = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++)
        if ((poly[i].y > y) != (poly[j].y > y)
            && x < (poly[j].x - poly[i].x) * (y - poly[i].y) / (poly[j].y - poly[i].y) + poly[i].x)
            in = !in;
    return in;
}

float sample(const Gray &g, double x, double y)
{
    const int x0 = int(x), y0 = int(y);
    const float fx = float(x - x0), fy = float(y - y0);
    const float *p = &g.p[size_t(y0) * size_t(g.w) + size_t(x0)];
    return (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[g.w] * (1 - fx) + p[g.w + 1] * fx) * fy;
}

Gray half(const Gray &g)
{
    // [1 4 6 4 1] both ways, every second pixel
    Gray t, o;
    o.w = t.w = g.w / 2;
    t.h = g.h;
    o.h = g.h / 2;
    t.p.resize(size_t(t.w) * size_t(t.h));
    o.p.resize(size_t(o.w) * size_t(o.h));
    for (int y = 0; y < t.h; ++y) {
        const float *s = &g.p[size_t(y) * size_t(g.w)];
        for (int x = 0; x < t.w; ++x) {
            const auto c = [&](int i) { return s[std::clamp(2 * x + i, 0, g.w - 1)]; };
            t.p[size_t(y) * size_t(t.w) + size_t(x)] = (c(-2) + c(2) + 4 * (c(-1) + c(1)) + 6 * c(0)) / 16;
        }
    }
    for (int y = 0; y < o.h; ++y) {
        const float *r[5];
        for (int i = 0; i < 5; ++i) r[i] = &t.p[size_t(std::clamp(2 * y + i - 2, 0, t.h - 1)) * size_t(t.w)];
        for (int x = 0; x < o.w; ++x)
            o.p[size_t(y) * size_t(o.w) + size_t(x)] = (r[0][x] + r[4][x] + 4 * (r[1][x] + r[3][x]) + 6 * r[2][x]) / 16;
    }
    return o;
}

Move solve(const std::vector<Pt> &p, const std::vector<Pt> &q, bool zoom, bool rotate)
{
    Pt pm, qm;
    for (size_t i = 0; i < p.size(); ++i) {
        pm.x += p[i].x; pm.y += p[i].y;
        qm.x += q[i].x; qm.y += q[i].y;
    }
    const double n = double(p.size());
    pm.x /= n; pm.y /= n; qm.x /= n; qm.y /= n;
    double dot = 0, cross = 0, len = 0;
    for (size_t i = 0; i < p.size(); ++i) {
        const double ax = p[i].x - pm.x, ay = p[i].y - pm.y, bx = q[i].x - qm.x, by = q[i].y - qm.y;
        dot += ax * bx + ay * by;
        cross += ax * by - ay * bx;
        len += ax * ax + ay * ay;
    }
    Move m;
    if (rotate) m.angle = std::atan2(cross, dot);
    if (zoom && len > 1e-9) m.scale = (rotate ? std::hypot(dot, cross) : dot) / len;
    if (m.scale < 1e-3) m.scale = 1e-3;
    const Pt c = m.apply(pm);            // x, y are 0 still
    m.x = qm.x - c.x;
    m.y = qm.y - c.y;
    return m;
}

} // namespace

Pt Move::apply(Pt p) const
{
    const double c = std::cos(angle) * scale, s = std::sin(angle) * scale;
    return {c * p.x - s * p.y + x, s * p.x + c * p.y + y};
}

Pt Move::undo(Pt q) const
{
    const double c = std::cos(angle) / scale, s = std::sin(angle) / scale;
    q.x -= x; q.y -= y;
    return {c * q.x + s * q.y, -s * q.x + c * q.y};
}

Tracker::Pyramid Tracker::pyramid(Gray g)
{
    Pyramid out{std::move(g)};
    while (out.size() < 5 && std::min(out.back().w, out.back().h) >= 60) out.push_back(half(out.back()));
    return out;
}

bool Tracker::follow(const Pyramid &a, const Pyramid &b, Pt p, Pt *q)
{
    constexpr int N = 2 * kHalf + 1;
    double dx = q->x - p.x, dy = q->y - p.y;         // where it is expected
    const int levels = int(std::min(a.size(), b.size()));
    dx /= 1 << (levels - 1);
    dy /= 1 << (levels - 1);
    for (int l = levels - 1; l >= 0; --l) {
        const Gray &A = a[size_t(l)], &B = b[size_t(l)];
        const double px = p.x / (1 << l), py = p.y / (1 << l);
        const auto fits = [&](const Gray &g, double x, double y, int m) {
            return x - kHalf - m >= 0 && y - kHalf - m >= 0 && x + kHalf + m + 1 < g.w && y + kHalf + m + 1 < g.h;
        };
        const auto finer = [&] { if (l > 0) { dx *= 2; dy *= 2; } };
        if (!fits(A, px, py, 1)) { if (l == 0) return false; finer(); continue; }
        float I[N * N], gx[N * N], gy[N * N];
        double xx = 0, xy = 0, yy = 0;
        for (int j = 0, i = 0; j < N; ++j)
            for (int k = 0; k < N; ++k, ++i) {
                const double x = px + k - kHalf, y = py + j - kHalf;
                I[i] = sample(A, x, y);
                gx[i] = (sample(A, x + 1, y) - sample(A, x - 1, y)) / 2;
                gy[i] = (sample(A, x, y + 1) - sample(A, x, y - 1)) / 2;
                xx += gx[i] * gx[i]; xy += gx[i] * gy[i]; yy += gy[i] * gy[i];
            }
        const double det = xx * yy - xy * xy;
        if (det < 1e-3) { if (l == 0) return false; finer(); continue; }
        const double sx = dx, sy = dy;
        bool out = false;
        for (int it = 0; it < 25; ++it) {
            if (!fits(B, px + dx, py + dy, 0)) { out = true; break; }
            double ex = 0, ey = 0;
            for (int j = 0, i = 0; j < N; ++j)
                for (int k = 0; k < N; ++k, ++i) {
                    const double d = I[i] - sample(B, px + dx + k - kHalf, py + dy + j - kHalf);
                    ex += d * gx[i]; ey += d * gy[i];
                }
            const double ux = (yy * ex - xy * ey) / det, uy = (xx * ey - xy * ex) / det;
            dx += ux; dy += uy;
            if (ux * ux + uy * uy < 1e-4) break;
        }
        if (out || std::hypot(dx - sx, dy - sy) > 3 * kHalf) {
            if (l == 0) return false;
            dx = sx; dy = sy;                       // a coarse level that ran away says nothing
        }
        finer();
    }
    *q = {p.x + dx, p.y + dy};
    return true;
}

// New points where the region is now, away from those that are there.
void Tracker::detect()
{
    const Gray &g = m_prev[0];
    std::vector<Pt> now;
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (const Pt &p : m_region) {
        now.push_back(m_move.apply(p));
        x0 = std::min(x0, now.back().x); x1 = std::max(x1, now.back().x);
        y0 = std::min(y0, now.back().y); y1 = std::max(y1, now.back().y);
    }
    constexpr int edge = kHalf + 3, r = 3;
    const int ax = std::max(edge, int(x0)), ay = std::max(edge, int(y0));
    const int bx = std::min(g.w - edge - 1, int(x1) + 1), by = std::min(g.h - edge - 1, int(y1) + 1);
    if (bx <= ax || by <= ay) return;
    struct Corner { float v; int x, y; };
    std::vector<Corner> cs;
    // every second pixel is enough: the points are only good places to look at
    const int step = double(bx - ax) * double(by - ay) > 40000 ? 2 : 1;
    float best = 0;
    for (int y = ay; y < by; y += step)
        for (int x = ax; x < bx; x += step) {
            if (!inside(now, x + 0.5, y + 0.5)) continue;
            float xx = 0, xy = 0, yy = 0;
            for (int j = -r; j <= r; ++j)
                for (int i = -r; i <= r; ++i) {
                    const float gx = g.at(x + i + 1, y + j) - g.at(x + i - 1, y + j);
                    const float gy = g.at(x + i, y + j + 1) - g.at(x + i, y + j - 1);
                    xx += gx * gx; xy += gx * gy; yy += gy * gy;
                }
            const float v = (xx + yy) / 2 - std::sqrt((xx - yy) * (xx - yy) / 4 + xy * xy);
            best = std::max(best, v);
            if (v > 60) cs.push_back({v, x, y});     // ~ 1 step of brightness across the patch
        }
    std::sort(cs.begin(), cs.end(), [](const Corner &a, const Corner &b) {
        return a.v != b.v ? a.v > b.v : a.y != b.y ? a.y < b.y : a.x < b.x;
    });
    const double apart = std::clamp(std::sqrt(double(bx - ax) * double(by - ay) / m_o.maxPoints) * 0.7, 3.0, 20.0);
    for (const Corner &c : cs) {
        if (int(m_pts.size()) >= m_o.maxPoints || c.v < best * 0.005f) break;
        const bool taken = std::any_of(m_pts.begin(), m_pts.end(), [&](const Point &p) {
            return std::hypot(p.now.x - c.x, p.now.y - c.y) < apart;
        });
        if (!taken) m_pts.push_back({m_move.undo({double(c.x), double(c.y)}), {double(c.x), double(c.y)}});
    }
}

bool Tracker::start(Gray first, std::vector<Pt> region, Options o)
{
    m_o = o;
    m_move = {};
    m_pts.clear();
    m_region = std::move(region);
    m_rng.seed(1);
    m_prev = pyramid(std::move(first));
    if (m_region.size() < 3) return false;
    detect();
    m_wanted = m_pts.size();
    return m_wanted >= kMinPoints;
}

bool Tracker::fit(const std::vector<Point> &pts, Move *out, std::vector<char> *inlier)
{
    const size_t n = pts.size();
    if (n < kMinPoints) return false;
    const auto score = [&](const Move &m, std::vector<char> *in) {
        size_t c = 0;
        for (size_t i = 0; i < n; ++i) {
            const Pt q = m.apply(pts[i].ref);
            const bool ok = std::hypot(q.x - pts[i].now.x, q.y - pts[i].now.y) < kInlier;
            (*in)[i] = ok;
            c += ok;
        }
        return c;
    };
    std::vector<char> in(n), best(n);
    size_t bestN = score(m_move, &best);
    std::uniform_int_distribution<size_t> pick(0, n - 1);
    for (int k = 0; k < 200; ++k) {
        const size_t a = pick(m_rng), b = pick(m_rng);
        if (a == b || std::hypot(pts[a].ref.x - pts[b].ref.x, pts[a].ref.y - pts[b].ref.y) < 4) continue;
        const size_t c = score(solve({pts[a].ref, pts[b].ref}, {pts[a].now, pts[b].now}, m_o.zoom, m_o.rotate), &in);
        if (c > bestN) { bestN = c; best = in; }
    }
    Move m = m_move;
    for (int k = 0; k < 3; ++k) {
        if (bestN < kMinPoints) return false;
        std::vector<Pt> p, q;
        for (size_t i = 0; i < n; ++i)
            if (best[i]) { p.push_back(pts[i].ref); q.push_back(pts[i].now); }
        m = solve(p, q, m_o.zoom, m_o.rotate);
        bestN = score(m, &best);
    }
    // a third of the points has to agree, else it is chance
    if (bestN < std::max(kMinPoints, n / 3)) return false;
    *out = m;
    *inlier = best;
    return true;
}

bool Tracker::next(Gray frame)
{
    if (m_prev.empty() || frame.w != m_prev[0].w || frame.h != m_prev[0].h) return false;
    Pyramid cur = pyramid(std::move(frame));
    std::vector<Point> moved;
    for (const Point &p : m_pts) {
        Pt q = p.now, back;
        if (!follow(m_prev, cur, p.now, &q)) continue;
        back = p.now;
        if (!follow(cur, m_prev, q, &back) || std::hypot(back.x - p.now.x, back.y - p.now.y) > 0.7) continue;
        moved.push_back({p.ref, q});
    }
    Move m;
    std::vector<char> in;
    if (!fit(moved, &m, &in)) return false;
    // from one frame to the next nothing grows or shrinks by a third
    if (m.scale / m_move.scale > 1.35 || m.scale / m_move.scale < 0.74) return false;
    m_move = m;
    m_pts.clear();
    for (size_t i = 0; i < moved.size(); ++i)
        if (in[i]) m_pts.push_back(moved[i]);
    m_prev = std::move(cur);
    if (m_pts.size() < std::max<size_t>(kMinPoints * 2, m_wanted * 6 / 10)) detect();
    return true;
}

} // namespace TrackMath
