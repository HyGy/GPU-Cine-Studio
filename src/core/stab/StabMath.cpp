#include "StabMath.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>
#include <thread>

namespace Stab {
namespace {

Vec operator+(const Vec &a, const Vec &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(const Vec &a, const Vec &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(const Vec &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(const Vec &a) { return std::sqrt(dot(a, a)); }

Quat operator*(const Quat &a, const Quat &b)
{
    return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
Quat back(const Quat &q) { return {q.w, -q.x, -q.y, -q.z}; }
Quat unit(const Quat &q)
{
    const double l = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return l > 0 ? Quat{q.w / l, q.x / l, q.y / l, q.z / l} : Quat();
}
Quat fromVec(const Vec &v)
{
    const double a = length(v), s = a > 1e-9 ? std::sin(a / 2) / a : .5;
    return {std::cos(a / 2), v.x * s, v.y * s, v.z * s};
}
Vec toVec(Quat q)
{
    if (q.w < 0) q = {-q.w, -q.x, -q.y, -q.z};
    const double s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z), k = s > 1e-9 ? 2 * std::atan2(s, q.w) / s : 2;
    return {q.x * k, q.y * k, q.z * k};
}

struct Mat { double m[3][3]; };
Mat matrix(const Quat &q)
{
    const double x = q.x, y = q.y, z = q.z, w = q.w;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}}};
}
Vec operator*(const Mat &a, const Vec &v)
{
    return {a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z, a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}
Mat operator*(const Mat &a, const Mat &b)
{
    Mat o{};
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) for (int k = 0; k < 3; ++k) o.m[i][j] += a.m[i][k] * b.m[k][j];
    return o;
}
Mat skew(const Vec &r) { return {{{0, -r.z, r.y}, {r.z, 0, -r.x}, {-r.y, r.x, 0}}}; }

// The knot before the time t (in pictures) and how far it is to the next.
struct Spot { int a; double w; };
Spot spot(size_t knots, double t)
{
    const double u = std::clamp(t * kKnots, 0., double(knots) - 1.001);
    const int a = int(u);
    return {a, u - a};
}
Quat turnAt(const std::vector<Quat> &turn, const Spot &s)
{
    const Quat &a = turn[size_t(s.a)];
    return a * fromVec(toVec(back(a) * turn[size_t(s.a) + 1]) * s.w);
}
Vec placeAt(const std::vector<Vec> &place, const Spot &s) { return place[size_t(s.a)] * (1 - s.w) + place[size_t(s.a) + 1] * s.w; }

// A x = b for a symmetric matrix whose values lie at most `band` beside the diagonal (Cholesky).
class Banded
{
public:
    Banded(int n, int band) : m_n(n), m_b(band), m_v(size_t(n) * size_t(band + 1), 0.) {}
    void clear() { std::fill(m_v.begin(), m_v.end(), 0.); }
    void add(int i, int j, double v) { if (j <= i) at(i, j) += v; }     // (the lower half alone)
    void operator+=(const Banded &o) { for (size_t i = 0; i < m_v.size(); ++i) m_v[i] += o.m_v[i]; }
    bool solve(std::vector<double> *x)
    {
        for (int i = 0; i < m_n; ++i) {
            const int first = std::max(0, i - m_b);
            double *ri = row(i);
            for (int j = first; j <= i; ++j) {
                const double *rj = row(j);
                double s = ri[j];
                for (int k = std::max(first, j - m_b); k < j; ++k) s -= ri[k] * rj[k];
                if (j < i) ri[j] = s / rj[j];
                else if (s <= 0 || !std::isfinite(s)) return false;
                else ri[i] = std::sqrt(s);
            }
        }
        std::vector<double> &b = *x;
        for (int i = 0; i < m_n; ++i) {
            const double *ri = row(i);
            double s = b[size_t(i)];
            for (int k = std::max(0, i - m_b); k < i; ++k) s -= ri[k] * b[size_t(k)];
            b[size_t(i)] = s / ri[i];
        }
        for (int i = m_n - 1; i >= 0; --i) {
            const double *ri = row(i);
            const double v = b[size_t(i)] /= ri[i];
            for (int k = std::max(0, i - m_b); k < i; ++k) b[size_t(k)] -= ri[k] * v;
        }
        return true;
    }
private:
    double *row(int i) { return m_v.data() + ptrdiff_t(i) * (m_b + 1) + m_b - i; }       // row(i)[j] = the value at i, j
    double &at(int i, int j) { return row(i)[j]; }
    int m_n, m_b;
    std::vector<double> m_v;
};

double rank(std::vector<double> v, double q)
{
    if (v.empty()) return 0;
    const auto i = v.begin() + ptrdiff_t(q * double(v.size() - 1));
    std::nth_element(v.begin(), i, v.end());
    return *i;
}

// At most `cap` of each pair of pictures, always the same ones.
std::vector<Match> some(const std::vector<Match> &all, int cap, unsigned seed)
{
    std::vector<Match> out;
    std::mt19937 g(seed);
    for (size_t i = 0; i < all.size();) {
        size_t e = i;
        while (e < all.size() && all[e].a == all[i].a && all[e].b == all[i].b) ++e;
        std::vector<Match> l(all.begin() + ptrdiff_t(i), all.begin() + ptrdiff_t(e));
        if (int(l.size()) > cap) {
            for (int k = 0; k < cap; ++k) std::swap(l[size_t(k)], l[size_t(k) + g() % (l.size() - size_t(k))]);
            l.resize(size_t(cap));
        }
        out.insert(out.end(), l.begin(), l.end());
        i = e;
    }
    return out;
}

struct Problem {
    const std::vector<Match> &m;
    std::vector<Vec> r1, r2;
    std::vector<double> t1, t2, s;                  // the times of the rows; one over the distance in the first picture
};
Problem problem(const std::vector<Match> &m, const Lens &lens, double readout, int height, const Depth *d)
{
    Problem p{m, {}, {}, {}, {}, {}};
    p.r1.reserve(m.size()); p.r2.reserve(m.size());
    for (const Match &x : m) {
        p.r1.push_back(lens.ray(x.x1, x.y1));
        p.r2.push_back(lens.ray(x.x2, x.y2));
        p.t1.push_back(x.a + readout * x.y1 / height);
        p.t2.push_back(x.b + readout * x.y2 / height);
        p.s.push_back(d ? double(d->at(x.a, x.x1, x.y1)) : 0.);
    }
    return p;
}

// Gauss-Newton with weights that forget outliers. places: the camera's place too.
bool iterate(const Problem &p, double f, std::vector<Quat> *turn, std::vector<Vec> *place, int from, int to, bool places, const std::vector<double> &base, double lamPlace, const Stop &stop, double lamTurn = .02)
{
    const int K = int(turn->size()), n = int(p.m.size()), U = places ? 6 : 3;
    if (n < 50) return false;
    int reach = 2;
    for (int i = 0; i < n; ++i) reach = std::max(reach, std::abs(spot(size_t(K), p.t2[size_t(i)]).a - spot(size_t(K), p.t1[size_t(i)]).a) + 1);
    const int band = (reach + 1) * U - 1;
    const int T = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 8);
    const double per = double(n) / K * 1e-3;
    for (int j = from; j < to; ++j) {
        if (stop()) return false;
        static constexpr double kFrom[] = {20, 10, 6, 4, 3, 2, 1.5};
        const double c = j < 7 ? kFrom[j] : 1.;
        std::vector<Banded> As(size_t(T), Banded(K * U, band));
        std::vector<std::vector<double>> gs(size_t(T), std::vector<double>(size_t(K * U), 0.));
        parallel(T, T, [&](int part) {
            Banded &A = As[size_t(part)];
            std::vector<double> &g = gs[size_t(part)];
            for (int i = int(int64_t(n) * part / T); i < int(int64_t(n) * (part + 1) / T); ++i) {
                const size_t k = size_t(i);
                const Spot a = spot(size_t(K), p.t1[k]), b = spot(size_t(K), p.t2[k]);
                const Mat Ra = matrix(turnAt(*turn, a)), Rb = matrix(turnAt(*turn, b));
                Vec v = Ra * p.r1[k];
                if (places) v = v + (placeAt(*place, a) - placeAt(*place, b)) * p.s[k];
                const double l = length(v);
                const Vec u = v * (1 / l), e = u - Rb * p.r2[k];
                const double en = length(e) * f, w = base[k] / (1 + (en / c) * (en / c));
                const double uu[3] = {u.x, u.y, u.z}, ee[3] = {e.x, e.y, e.z};
                Mat P;
                for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) P.m[y][x] = ((x == y) - uu[y] * uu[x]) / l;
                const Mat J1 = P * (Ra * skew(p.r1[k])), J2 = Rb * skew(p.r2[k]);
                double J[2][3][6];
                const double placeBy = p.s[k] * (j < 4 ? 1e-3 : 1.);        // the turning first
                for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) {
                    J[0][y][x] = -J1.m[y][x];
                    J[1][y][x] = J2.m[y][x];
                    J[0][y][x + 3] = P.m[y][x] * placeBy;
                    J[1][y][x + 3] = -P.m[y][x] * placeBy;
                }
                const struct { int knot; double by; int of; } parts[4] = {{a.a, 1 - a.w, 0}, {a.a + 1, a.w, 0}, {b.a, 1 - b.w, 1}, {b.a + 1, b.w, 1}};
                double H[2][2][6][6], G[2][6];
                for (int s = 0; s < 2; ++s) for (int x = 0; x < U; ++x) {
                    G[s][x] = w * (J[s][0][x] * ee[0] + J[s][1][x] * ee[1] + J[s][2][x] * ee[2]);
                    for (int t = 0; t < 2; ++t) for (int y = 0; y < U; ++y) H[s][t][x][y] = w * (J[s][0][x] * J[t][0][y] + J[s][1][x] * J[t][1][y] + J[s][2][x] * J[t][2][y]);
                }
                for (const auto &q : parts) {
                    for (int x = 0; x < U; ++x) g[size_t(q.knot * U + x)] += G[q.of][x] * q.by;
                    for (const auto &r : parts) {
                        const double by = q.by * r.by;
                        if (r.knot > q.knot) continue;
                        for (int x = 0; x < U; ++x) for (int y = 0; y < U; ++y) A.add(q.knot * U + x, r.knot * U + y, H[q.of][r.of][x][y] * by);
                    }
                }
            }
        });
        Banded &A = As[0];
        std::vector<double> &g = gs[0];
        for (int t = 1; t < T; ++t) { A += As[size_t(t)]; for (size_t i = 0; i < g.size(); ++i) g[i] += gs[size_t(t)][i]; }
        // an even movement costs nothing, its changes do
        std::vector<Vec> inc(size_t(K) - 1);
        for (int i = 0; i + 1 < K; ++i) inc[size_t(i)] = toVec(back((*turn)[size_t(i)]) * (*turn)[size_t(i) + 1]);
        static constexpr double D[3] = {1, -2, 1};
        for (int i = 0; i + 2 < K; ++i) {
            const Vec bend = inc[size_t(i) + 1] - inc[size_t(i)];
            const Vec jump = places ? (*place)[size_t(i)] - (*place)[size_t(i) + 1] * 2 + (*place)[size_t(i) + 2] : Vec();
            const double bb[3] = {bend.x, bend.y, bend.z}, jj[3] = {jump.x, jump.y, jump.z};
            for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) {
                for (int z = 0; z < 3; ++z) A.add((i + y) * U + z, (i + x) * U + z, D[y] * D[x] * lamTurn * per);
                if (places) for (int z = 0; z < 3; ++z) A.add((i + y) * U + 3 + z, (i + x) * U + 3 + z, D[y] * D[x] * lamPlace * .02 * per);
            }
            for (int y = 0; y < 3; ++y) for (int z = 0; z < 3; ++z) {
                g[size_t((i + y) * U + z)] += D[y] * bb[z] * lamTurn * per;
                if (places) g[size_t((i + y) * U + 3 + z)] += D[y] * jj[z] * lamPlace * .02 * per;
            }
        }
        for (int i = 0; i < K * U; ++i) A.add(i, i, 1e-6);
        for (double &x : g) x = -x;
        if (!A.solve(&g)) return false;
        for (int i = 0; i < K; ++i) {
            const double *x = &g[size_t(i * U)];
            (*turn)[size_t(i)] = unit((*turn)[size_t(i)] * fromVec({x[0], x[1], x[2]}));
            if (places && j >= 4) (*place)[size_t(i)] = (*place)[size_t(i)] + Vec{x[3], x[4], x[5]};
        }
    }
    return true;
}

// How wrong a match is, in points of the second picture
double wrong(const Problem &p, size_t k, const Lens &lens, const std::vector<Quat> &turn, const std::vector<Vec> &place)
{
    const Spot a = spot(turn.size(), p.t1[k]), b = spot(turn.size(), p.t2[k]);
    Vec v = matrix(turnAt(turn, a)) * p.r1[k];
    if (!place.empty()) v = v + (placeAt(place, a) - placeAt(place, b)) * p.s[k];
    double x, y;
    lens.point(matrix(back(turnAt(turn, b))) * v, &x, &y);
    return std::hypot(x - double(p.m[k].x2), y - double(p.m[k].y2));
}

std::vector<float> gauss(const std::vector<float> &v, int w, int h, double sigma)
{
    const int r = std::max(1, int(std::ceil(3 * sigma)));
    std::vector<float> k(size_t(2 * r + 1)), t(v.size()), o(v.size());
    float sum = 0;
    for (int i = -r; i <= r; ++i) sum += k[size_t(i + r)] = float(std::exp(-i * i / (2 * sigma * sigma)));
    for (float &x : k) x /= sum;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        float s = 0;
        for (int i = -r; i <= r; ++i) s += k[size_t(i + r)] * v[size_t(y) * size_t(w) + size_t(std::clamp(x + i, 0, w - 1))];
        t[size_t(y) * size_t(w) + size_t(x)] = s;
    }
    for (int y = 0; y < h; ++y) for (int i = -r; i <= r; ++i) {
        const float *from = &t[size_t(std::clamp(y + i, 0, h - 1)) * size_t(w)], by = k[size_t(i + r)];
        float *l = &o[size_t(y) * size_t(w)];
        for (int x = 0; x < w; ++x) l[x] += by * from[x];
    }
    return o;
}

} // namespace

void parallel(int n, int threads, const std::function<void(int)> &fn)
{
    threads = std::min(n, threads);
    if (threads <= 1) { for (int i = 0; i < n; ++i) fn(i); return; }
    std::atomic<int> next{0};
    std::vector<std::thread> l;
    for (int t = 0; t < threads; ++t) l.emplace_back([&] { for (int i; (i = next++) < n;) fn(i); });
    for (std::thread &t : l) t.join();
}

// ---- the lens

static constexpr int kSteps = 3000;
static constexpr double kWidest = 1.5;              // the angle the table goes to

Lens::Lens(double f, const std::array<double, 4> &k, double cx, double cy) : m_f(f), m_cx(cx), m_cy(cy), m_k(k), m_r(size_t(kSteps) + 1)
{
    // behind the corner of the picture the formula may turn back: there it goes on evenly
    const double d = kWidest / kSteps;
    for (int i = 1; i <= kSteps; ++i) {
        const double a = i * d, q = a * a, r = a * (1 + q * (k[0] + q * (k[1] + q * (k[2] + q * k[3]))));
        m_r[size_t(i)] = std::max(r, m_r[size_t(i) - 1] + .2 * d);
    }
}

Vec Lens::ray(double x, double y) const
{
    const double dx = (x - m_cx) / m_f, dy = (y - m_cy) / m_f, r = std::hypot(dx, dy);
    if (r < 1e-9) return {0, 0, 1};
    const size_t i = size_t(std::clamp<ptrdiff_t>(std::upper_bound(m_r.begin(), m_r.end(), r) - m_r.begin(), 1, kSteps));
    const double a = (double(i) - 1 + std::min(1., (r - m_r[i - 1]) / (m_r[i] - m_r[i - 1]))) * kWidest / kSteps, s = std::sin(a) / r;
    return {dx * s, dy * s, std::cos(a)};
}

void Lens::point(const Vec &v, double *x, double *y) const
{
    const double s = std::hypot(v.x, v.y);
    if (s < 1e-12) { *x = m_cx; *y = m_cy; return; }
    const double u = std::min(std::atan2(s, v.z) * kSteps / kWidest, kSteps - 1e-6);
    const size_t i = size_t(u);
    const double r = (m_r[i] + (m_r[i + 1] - m_r[i]) * (u - double(i))) * m_f / s;
    *x = v.x * r + m_cx;
    *y = v.y * r + m_cy;
}

// ---- the distances

float Depth::at(int picture, double x, double y) const
{
    const std::vector<float> &v = of[size_t(picture)];
    const double u = std::clamp((x - (cell - 1) / 2.) / cell, 0., w - 1.), q = std::clamp((y - (cell - 1) / 2.) / cell, 0., h - 1.);
    const int a = std::min(int(u), w - 2), b = std::min(int(q), h - 2);
    const float s = float(u - a), t = float(q - b), *l = &v[size_t(b) * size_t(w) + size_t(a)];
    return (l[0] * (1 - s) + l[1] * s) * (1 - t) + (l[w] * (1 - s) + l[w + 1] * s) * t;
}

void scaleDepth(Depth *d, const Lens &lens, int width, int height)
{
    const int n = int(d->of.size());
    std::vector<Vec> rays(size_t(d->w) * size_t(d->h));
    std::vector<size_t> ground;
    for (int y = 0; y < d->h; ++y) for (int x = 0; x < d->w; ++x) {
        const double px = x * d->cell + (d->cell - 1) / 2., py = y * d->cell + (d->cell - 1) / 2.;
        const size_t i = size_t(y) * size_t(d->w) + size_t(x);
        rays[i] = lens.ray(px, py);
        if (py > height * .72 && px > width * .25 && px < width * .8 && (d->cell > 4 || (x + y) % 2 == 0)) ground.push_back(i);
    }
    std::vector<double> high(static_cast<size_t>(n));
    parallel(n, 8, [&](int p) {
        std::vector<float> &v = d->of[size_t(p)];
        for (size_t i = 0; i < v.size(); ++i) v[i] = std::max(0.f, v[i]) * float(rays[i].z);      // along the ray, not along the view
        // a plane: m . ray = one over the distance
        Vec m;
        double typical = 0;
        for (int round = 0; round < 6; ++round) {
            double A[3][4] = {};
            for (const size_t i : ground) {
                const Vec &r = rays[i];
                const double e = std::abs(dot(r, m) - double(v[i])), w = round ? 1 / (1 + std::pow(e / (typical * 2 + 1e-6), 2)) : 1, q[4] = {r.x, r.y, r.z, double(v[i])};
                for (int a = 0; a < 3; ++a) for (int b = 0; b < 4; ++b) A[a][b] += w * q[a] * q[b];
            }
            for (int a = 0; a < 3; ++a) A[a][a] += 1e-9;
            for (int a = 0; a < 3; ++a) for (int b = 0; b < 3; ++b) if (a != b) { const double k = A[b][a] / A[a][a]; for (int c = a; c < 4; ++c) A[b][c] -= k * A[a][c]; }
            m = {A[0][3] / A[0][0], A[1][3] / A[1][1], A[2][3] / A[2][2]};
            std::vector<double> es;
            for (const size_t i : ground) es.push_back(std::abs(dot(rays[i], m) - double(v[i])));
            typical = rank(es, .5);
        }
        high[size_t(p)] = std::max(1e-6, length(m));
    });
    for (int p = 0; p < n; ++p) {
        double s = 0;
        for (int k = -6; k <= 6; ++k) s += high[size_t(std::clamp(p + k, 0, n - 1))];
        const float by = float(13 / s);
        for (float &x : d->of[size_t(p)]) x *= by;
    }
}

// ---- the motion

static std::vector<double> farFirst(const std::vector<Match> &m, int height)
{
    std::vector<double> b;
    for (const Match &x : m) b.push_back(1 / (1 + std::exp((double(x.y1) - height * .5) / (height / 36.))) + .02);
    return b;
}

double findReadout(const std::vector<Match> &all, int pictures, int width, int height, Lens *lens, bool lensToo, const Stop &stop)
{
    // three short pieces, the turning alone, what is in the upper half counts
    const int piece = std::min(24, pictures);
    std::vector<std::vector<Match>> pieces;
    for (const double at : {.1, .5, .9}) {
        const int first = int((pictures - piece) * at);
        std::vector<Match> l;
        for (Match m : all) if (m.a >= first && m.b < first + piece) { m.a -= first; m.b -= first; l.push_back(m); }
        pieces.push_back(some(l, 90, 5));
        if (pictures <= piece) break;
    }
    const std::array<double, 2> middle{width / 2. - .5, height / 2. - .5};
    const auto cost = [&](double f, double k, double ro) {
        if (f < .25 * width || f > 3. * width || k < -.25 || k > .6) return 1e9;
        const Lens l = lensToo ? Lens(f, {k, 0, 0, 0}, middle[0], middle[1]) : *lens;
        double sum = 0, by = 0;
        for (const auto &m : pieces) {
            std::vector<Quat> turn(size_t(piece * kKnots + kKnots));
            const Problem p = problem(m, l, ro, height, nullptr);
            const std::vector<double> base = farFirst(m, height);
            // (stiffer than usual: a camera that may move in any way within a picture explains every read-out)
            if (!iterate(p, l.f(), &turn, nullptr, 0, 9, false, base, 0, stop, 50)) continue;
            for (size_t i = 0; i < m.size(); ++i) { const double e = wrong(p, i, l, turn, {}); sum += base[i] * std::log1p(e * e); by += base[i]; }
        }
        return by > 0 ? sum / by : 1e9;
    };
    struct Try { double f, k, ro, cost; };
    std::vector<Try> tries;
    if (lensToo) for (const double f : {.4, .55, .75, 1.1}) for (const double k : {0., .2}) for (const double ro : {.1, .6, .95}) tries.push_back({f * width, k, ro, 0});
    else for (const double ro : {0., .2, .4, .6, .8, .97}) tries.push_back({lens->f(), 0, ro, 0});
    const auto run = [&](std::vector<Try> *l) { parallel(int(l->size()), 6, [&](int i) { Try &t = (*l)[size_t(i)]; t.cost = stop() ? 1e9 : cost(t.f, t.k, t.ro); }); };
    run(&tries);
    const auto less = [](const Try &a, const Try &b) { return a.cost < b.cost; };
    Try best = *std::min_element(tries.begin(), tries.end(), less);
    for (double df = lensToo ? .08 * width : 0, dk = lensToo ? .08 : 0, dr = .1; dr > .01 && !stop();) {
        std::vector<Try> near;
        for (const int s : {-1, 1}) {
            near.push_back({best.f, best.k, std::clamp(best.ro + s * dr, 0., 1.), 0});
            if (lensToo) { near.push_back({best.f + s * df, best.k, best.ro, 0}); near.push_back({best.f, best.k + s * dk, best.ro, 0}); }
        }
        run(&near);
        const Try b = *std::min_element(near.begin(), near.end(), less);
        if (b.cost < best.cost - 1e-6) best = b;
        else { df /= 2; dk /= 2; dr /= 2; }
    }
    if (lensToo) *lens = Lens(best.f, {best.k, 0, 0, 0}, middle[0], middle[1]);
    return best.ro;
}

bool solve(Motion *m, const std::vector<Match> &all, double *left, const Stop &stop, const std::function<void(double)> &progress)
{
    const int K = m->pictures * kKnots + kKnots;
    m->turn.assign(size_t(K), {});
    m->place.assign(size_t(K), {});
    const auto weights = [](const Problem &p) { std::vector<double> b; for (const double s : p.s) b.push_back(1 / (1 + (s / .35) * (s / .35)) + .05); return b; };
    const std::vector<Match> few = some(all, 220, 2);
    {
        const Problem p = problem(few, m->lens, m->readout, m->height, &m->depth);
        if (!iterate(p, m->lens.f(), &m->turn, &m->place, 0, 16, true, weights(p), .3, stop)) return false;
    }
    progress(.5);
    // what the model calls far or near -> what the motion shows: one curve for the recording
    {
        const std::vector<Match> many = some(all, 500, 9);
        const Problem p = problem(many, m->lens, m->readout, m->height, &m->depth);
        std::vector<std::array<double, 3>> seen;            // the model's, the motion's, how sure
        for (size_t k = 0; k < many.size(); ++k) {
            const Spot a = spot(size_t(K), p.t1[k]), b = spot(size_t(K), p.t2[k]);
            const Vec A = matrix(turnAt(m->turn, a)) * p.r1[k], B = matrix(turnAt(m->turn, b)) * p.r2[k], d = placeAt(m->place, a) - placeAt(m->place, b);
            const Vec P = d - A * dot(A, d);
            const double w = dot(P, P);
            if (w > .004) seen.push_back({p.s[k], dot(B - A, P) / (w + 1e-9), w});
        }
        std::vector<double> X{0}, Y{0};
        constexpr double from[] = {.008, .02, .04, .06, .09, .13, .18, .25}, to[] = {.02, .04, .06, .09, .13, .18, .25, .35};
        for (int i = 0; i < 8; ++i) {
            std::vector<std::array<double, 3>> l;
            std::vector<double> s;
            double sum = 0;
            for (const auto &x : seen) if (x[0] >= from[i] && x[0] < to[i]) { l.push_back({x[1], x[2], 0}); s.push_back(x[0]); sum += x[2]; }
            if (l.size() < 200) continue;
            std::sort(l.begin(), l.end());
            double half = 0;
            size_t k = 0;
            while (k + 1 < l.size() && (half += l[k][1]) < sum / 2) ++k;
            X.push_back(rank(s, .5));
            Y.push_back(std::max(l[k][0], Y.back()));
        }
        X.push_back(.42); Y.push_back(std::max(.42, Y.back()));
        X.push_back(3); Y.push_back(std::max(3., Y.back()));
        parallel(m->pictures, 8, [&](int i) {
            for (float &v : m->depth.of[size_t(i)]) {
                size_t k = 1;
                while (k + 1 < X.size() && double(v) > X[k]) ++k;
                v = float(Y[k - 1] + (Y[k] - Y[k - 1]) * std::clamp((double(v) - X[k - 1]) / std::max(1e-9, X[k] - X[k - 1]), 0., 1.));
            }
        });
    }
    if (stop()) return false;
    {
        const Problem p = problem(few, m->lens, m->readout, m->height, &m->depth);
        if (!iterate(p, m->lens.f(), &m->turn, &m->place, 6, 15, true, weights(p), .3, stop)) return false;
        std::vector<double> e;
        for (size_t k = 0; k < few.size(); ++k) if (p.s[k] < .2) e.push_back(wrong(p, k, m->lens, m->turn, m->place));
        *left = rank(e, .5);
    }
    progress(.9);
    // for drawing: smooth over the picture and in time
    std::vector<std::vector<float>> calm(m->depth.of.size());
    parallel(m->pictures, 8, [&](int i) { calm[size_t(i)] = gauss(m->depth.of[size_t(i)], m->depth.w, m->depth.h, 16. / m->depth.cell); });
    parallel(m->pictures, 8, [&](int i) {
        std::vector<float> &o = m->depth.of[size_t(i)];
        std::fill(o.begin(), o.end(), 0.f);
        for (int k = -2; k <= 2; ++k) {
            const std::vector<float> &v = calm[size_t(std::clamp(i + k, 0, m->pictures - 1))];
            const float by = float(3 - std::abs(k)) / 9;
            for (size_t x = 0; x < o.size(); ++x) o[x] += by * v[x];
        }
    });
    // it is so smooth now that fewer places say the same
    Depth &d = m->depth;
    const int w = d.w / 2, h = d.h / 2;
    for (std::vector<float> &v : d.of) {
        std::vector<float> o(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            const float *l = &v[size_t(y) * 2 * size_t(d.w) + size_t(x) * 2];
            o[size_t(y) * size_t(w) + size_t(x)] = (l[0] + l[1] + l[d.w] + l[d.w + 1]) / 4;
        }
        v = std::move(o);
    }
    d.w = w;
    d.h = h;
    d.cell *= 2;
    return true;
}

// ---- the calm way

// Mean over time with the weights of a bell; before the start and behind the end it goes on as it was there.
static std::vector<std::array<double, 4>> calmed(const std::vector<std::array<double, 4>> &v, double sigma)
{
    const int n = int(v.size()), r = std::min(int(3 * sigma) + 1, n - 1);
    std::vector<std::array<double, 4>> o(v.size());
    for (int i = 0; i < n; ++i) {
        std::array<double, 4> sum{};
        double by = 0;
        for (int k = -r; k <= r; ++k) {
            const double w = std::exp(-k * k / (2 * std::max(sigma, 1e-3) * std::max(sigma, 1e-3)));
            const int at = i + k;
            for (size_t c = 0; c < 4; ++c) {
                const double x = at < 0 ? 2 * v[0][c] - v[size_t(-at)][c] : at >= n ? 2 * v[size_t(n - 1)][c] - v[size_t(2 * (n - 1) - at)][c] : v[size_t(at)][c];
                sum[c] += w * x;
            }
            by += w;
        }
        for (size_t c = 0; c < 4; ++c) o[size_t(i)][c] = sum[c] / by;
    }
    return o;
}

// Places of the new picture (relative to its middle, 1 = its half width) -> places in the recorded one.
static void carry(const Motion &m, const Way &way, int i, const Quat &turn, double x, double y, double *px, double *py)
{
    const double s = m.width / 2. / way.wish.zoom;
    const Vec v = matrix(turn) * m.lens.ray(x * s + m.width / 2. - .5, y * s + m.height / 2. - .5);
    double u, w;
    m.lens.point(matrix(back(turnAt(m.turn, spot(m.turn.size(), i + m.readout / 2)))) * v, &u, &w);
    for (int round = 0; round < 5; ++round) {
        // the row it lies in says when it was recorded, and its distance how much the place of the camera counts
        const Spot t = spot(m.turn.size(), i + m.readout * std::clamp(w, 0., double(m.height)) / m.height);
        Vec d = (way.place[size_t(i)] - placeAt(m.place, t)) * way.wish.bounce;
        const double l = length(d);
        d = d * (std::tanh(l / .2) * .2 / (l + 1e-9));
        double nx, ny;
        m.lens.point(matrix(back(turnAt(m.turn, t))) * (v + d * double(m.depth.at(i, u, w))), &nx, &ny);
        u = .3 * u + .7 * nx;
        w = .3 * w + .7 * ny;
    }
    *px = u;
    *py = w;
}

bool smooth(const Motion &m, const Wish &wish, double aspect, Way *to, const Stop &stop)
{
    const int n = m.pictures;
    if (n < 2) return false;
    to->wish = wish;
    std::vector<std::array<double, 4>> q, c;
    for (int i = 0; i < n; ++i) {
        const Spot s = spot(m.turn.size(), i + m.readout / 2);
        Quat t = turnAt(m.turn, s);
        if (i && t.w * q.back()[0] + t.x * q.back()[1] + t.y * q.back()[2] + t.z * q.back()[3] < 0) t = {-t.w, -t.x, -t.y, -t.z};
        const Vec p = placeAt(m.place, s);
        q.push_back({t.w, t.x, t.y, t.z});
        c.push_back({p.x, p.y, p.z, 0});
    }
    to->place.clear();
    for (const auto &p : calmed(c, wish.smoothing * .62 * wish.fps)) to->place.push_back({p[0], p[1], p[2]});
    // where the edge of the recording would be seen the smoothing gives way, step by step
    constexpr double steps[] = {1, .8, .62, .48, .36, .26, .18, .12, .07, .03, .001};
    constexpr int L = 11;
    std::vector<std::vector<std::array<double, 4>>> level(L);
    parallel(L, 8, [&](int l) { level[size_t(l)] = calmed(q, steps[l] * (l + 1 < L ? wish.smoothing : 1) * wish.fps); });
    const auto at = [](const std::array<double, 4> &a) { return unit({a[0], a[1], a[2], a[3]}); };
    const auto bad = [&](int i, const Quat &t) {
        const auto out = [&](double x, double y) {
            double u, v;
            carry(m, *to, i, t, x, y, &u, &v);
            return u < 0 || v < 0 || u > m.width - 1 || v > m.height - 1;
        };
        for (int k = 0; k <= 16; ++k) if (out(k / 8. - 1, -1 / aspect) || out(k / 8. - 1, 1 / aspect)) return true;
        for (int k = 0; k <= 9; ++k) if (out(-1, (k / 4.5 - 1) / aspect) || out(1, (k / 4.5 - 1) / aspect)) return true;
        return false;
    };
    std::vector<double> need(size_t(n), 0.);
    parallel(n, 16, [&](int i) {
        int l = 0;
        while (!stop() && l < L - 1 && bad(i, at(level[size_t(l)][size_t(i)]))) ++l;
        need[size_t(i)] = l;
    });
    if (stop()) return false;
    constexpr int r = 12;
    std::vector<double> most(size_t(n), 0.);
    for (int i = 0; i < n; ++i) for (int k = -r; k <= r; ++k) most[size_t(i)] = std::max(most[size_t(i)], need[size_t(std::clamp(i + k, 0, n - 1))]);
    to->turn.clear();
    to->tight = to->empty = 0;
    for (int i = 0; i < n; ++i) {
        double sum = 0, by = 0;
        for (int k = -r; k <= r; ++k) { const double w = .5 + .5 * std::cos(M_PI * k / (r + 1)); sum += w * most[size_t(std::clamp(i + k, 0, n - 1))]; by += w; }
        const double l = sum / by;
        const int a = std::min(int(l), L - 2);
        std::array<double, 4> t;
        for (size_t k = 0; k < 4; ++k) t[k] = level[size_t(a)][size_t(i)][k] * (1 - (l - a)) + level[size_t(a) + 1][size_t(i)][k] * (l - a);
        to->turn.push_back(at(t));
        to->tight += l > .5;
    }
    std::atomic<int> empty{0};
    parallel(n, 16, [&](int i) { if (bad(i, to->turn[size_t(i)])) ++empty; });
    to->empty = empty;
    return !stop();
}

std::vector<float> map(const Motion &m, const Way &way, int picture, int width, int height, int step)
{
    const int w = width / step + 2, h = height / step + 2;
    std::vector<float> o(size_t(w) * size_t(h) * 2);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        double u, v;
        carry(m, way, picture, way.turn[size_t(picture)], (x * step + .5) * 2. / width - 1, ((y * step + .5) * 2. - height) / width, &u, &v);
        const size_t i = (size_t(y) * size_t(w) + size_t(x)) * 2;
        o[i] = float(u);
        o[i + 1] = float(v);
    }
    return o;
}

void draw(const uint8_t *from, int fw, int fh, int fstride, uint8_t *to, int width, int height, int stride,
          const std::vector<float> &map, int step, double scale, int threads)
{
    // six points wide (Lanczos 3), 256 places between two points; whole numbers, 1 = 1 << 14
    static const std::vector<std::array<int16_t, 6>> table = [] {
        std::vector<std::array<int16_t, 6>> t(257);
        for (int i = 0; i <= 256; ++i) {
            double v[6], sum = 0;
            for (int k = 0; k < 6; ++k) {
                const double d = M_PI * (k - 2 - i / 256.);
                sum += v[k] = std::abs(d) < 1e-9 ? 1 : std::abs(d) >= 3 * M_PI ? 0 : 3 * std::sin(d) * std::sin(d / 3) / (d * d);
            }
            int all = 0;
            for (int k = 0; k < 6; ++k) all += t[size_t(i)][size_t(k)] = int16_t(std::lround(v[k] / sum * 16384));
            t[size_t(i)][i < 128 ? 2 : 3] = int16_t(t[size_t(i)][i < 128 ? 2 : 3] + 16384 - all);
        }
        return t;
    }();
    const int w = width / step + 2;
    constexpr int kRows = 16;
    parallel((height + kRows - 1) / kRows, threads, [&](int block) {
        for (int y = block * kRows; y < std::min(height, (block + 1) * kRows); ++y) {
            uint8_t *l = to + ptrdiff_t(y) * stride;
            const int gy = y / step;
            const float ty = float(y - gy * step) / float(step);
            const float *g = &map[size_t(gy) * size_t(w) * 2];
            for (int x = 0; x < width; ++x) {
                const int gx = x / step;
                const float tx = float(x - gx * step) / float(step);
                const float *a = g + gx * 2, *b = a + w * 2;
                const float u = ((a[0] * (1 - tx) + a[2] * tx) * (1 - ty) + (b[0] * (1 - tx) + b[2] * tx) * ty + .5f) * float(scale) - .5f;
                const float v = ((a[1] * (1 - tx) + a[3] * tx) * (1 - ty) + (b[1] * (1 - tx) + b[3] * tx) * ty + .5f) * float(scale) - .5f;
                if (!(u > -1 && v > -1 && u < float(fw) && v < float(fh))) { l[x * 4] = l[x * 4 + 1] = l[x * 4 + 2] = 0; l[x * 4 + 3] = 255; continue; }
                const int iu = int(std::floor(u)), iv = int(std::floor(v));
                const std::array<int16_t, 6> &cx = table[size_t((u - float(iu)) * 256 + .5f)], &cy = table[size_t((v - float(iv)) * 256 + .5f)];
                int sum[4] = {};
                const bool inside = iu >= 2 && iu + 4 < fw;
                for (int r = 0; r < 6; ++r) {
                    const uint8_t *s = from + ptrdiff_t(std::clamp(iv + r - 2, 0, fh - 1)) * fstride;
                    int row[4] = {};
                    for (int k = 0; k < 6; ++k) {
                        const uint8_t *p = s + 4 * (inside ? iu + k - 2 : std::clamp(iu + k - 2, 0, fw - 1));
                        for (int c = 0; c < 4; ++c) row[c] += cx[size_t(k)] * p[c];
                    }
                    for (int c = 0; c < 4; ++c) sum[c] += (row[c] >> 8) * cy[size_t(r)];
                }
                for (int c = 0; c < 3; ++c) l[x * 4 + c] = uint8_t(std::clamp((sum[c] + (1 << 19)) >> 20, 0, 255));
                l[x * 4 + 3] = 255;
            }
        }
    });
}

} // namespace Stab
