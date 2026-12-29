#include "MaskMath.h"

#include <algorithm>
#include <cmath>

namespace MaskMath {
namespace {

struct Taps { int first = 0; std::vector<float> k; };

// For every one of n places over [from, from + length): which source pixels, how much of
// each. What is outside the picture adds nothing (black).
std::vector<Taps> taps(double from, double length, int n, int size)
{
    std::vector<Taps> out(static_cast<size_t>(n));
    const double step = length / n, reach = std::max(1.0, step);
    for (int i = 0; i < n; ++i) {
        const double c = from + (i + 0.5) * step;
        const int a = int(std::floor(c - reach)), b = int(std::ceil(c + reach));
        double sum = 0;
        std::vector<double> k;
        for (int s = a; s <= b; ++s) {
            // enlarging: linear between the pixels; reducing: what the place covers
            const double w = step <= 1 ? std::max(0.0, 1 - std::abs(s + 0.5 - c))
                : std::max(0.0, std::min(s + 1.0, c + step / 2) - std::max(double(s), c - step / 2));
            k.push_back(w);
            sum += w;
        }
        Taps &t = out[size_t(i)];
        t.first = std::clamp(a, 0, size);
        for (int s = a; s <= b; ++s)
            if (s >= 0 && s < size) t.k.push_back(float(k[size_t(s - a)] / sum));
    }
    return out;
}

} // namespace

int Mask::area() const { return int(std::count_if(v.begin(), v.end(), [](float x) { return x > 0; })); }

QSize workSize(const QSize &p)
{
    const double k = std::min(1.0, 1280.0 / std::max(1, std::max(p.width(), p.height())));
    return {std::max(1, int(std::lround(p.width() * k))), std::max(1, int(std::lround(p.height() * k)))};
}

QByteArray pixels(const QImage &picture, const Cut &cut, int nx, int ny, const float mean[3], const float dev[3])
{
    const QImage img = picture.depth() == 32 ? picture : picture.convertToFormat(QImage::Format_RGB32);
    const auto tx = taps(cut.x, cut.w, nx, img.width()), ty = taps(cut.y, cut.h, ny, img.height());
    QByteArray out(qsizetype(nx) * ny * 3 * qsizetype(sizeof(float)), Qt::Uninitialized);
    float *o = reinterpret_cast<float *>(out.data());
    // rows of the picture, already nx wide, made when first needed
    std::vector<std::vector<float>> rows(static_cast<size_t>(img.height()));
    std::vector<float> sum(size_t(nx) * 3);
    for (int y = 0; y < ny; ++y) {
        const Taps &t = ty[size_t(y)];
        std::fill(sum.begin(), sum.end(), 0.f);
        for (size_t j = 0; j < t.k.size(); ++j) {
            if (t.k[j] == 0) continue;
            std::vector<float> &r = rows[size_t(t.first) + j];
            if (r.empty()) {
                r.assign(size_t(nx) * 3, 0.f);
                const QRgb *s = reinterpret_cast<const QRgb *>(img.constScanLine(t.first + int(j)));
                for (int x = 0; x < nx; ++x) {
                    const Taps &h = tx[size_t(x)];
                    for (size_t i = 0; i < h.k.size(); ++i) {
                        const QRgb p = s[size_t(h.first) + i];
                        r[size_t(x) * 3] += h.k[i] * qRed(p);
                        r[size_t(x) * 3 + 1] += h.k[i] * qGreen(p);
                        r[size_t(x) * 3 + 2] += h.k[i] * qBlue(p);
                    }
                }
            }
            for (size_t i = 0; i < sum.size(); ++i) sum[i] += t.k[j] * r[i];
        }
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < nx; ++x)
                o[(qsizetype(c) * ny + y) * nx + x] = (sum[size_t(x) * 3 + size_t(c)] / 255.f - mean[c]) / dev[c];
        for (int j = y ? ty[size_t(y) - 1].first : 0; j < t.first; ++j) std::vector<float>().swap(rows[size_t(j)]);
    }
    return out;
}

QByteArray rgb(const QImage &picture, const Cut &cut, int n)
{
    static const float none[3] = {0, 0, 0}, one[3] = {1, 1, 1};
    const QByteArray f = pixels(picture, cut, n, none, one);
    const float *v = reinterpret_cast<const float *>(f.constData());
    const qsizetype all = qsizetype(n) * n;
    QByteArray out(all * 3, Qt::Uninitialized);
    for (int c = 0; c < 3; ++c) for (qsizetype i = 0; i < all; ++i) out[i * 3 + c] = char(uchar(std::clamp(v[c * all + i] * 255 + 0.5f, 0.f, 255.f)));
    return out;
}

QByteArray cutOut(const QImage &gray, const Cut &cut, const QSize &picture, int n)
{
    const double kx = double(gray.width()) / picture.width(), ky = double(gray.height()) / picture.height();
    const QByteArray three = rgb(gray, {cut.x * kx, cut.y * ky, cut.w * kx, cut.h * ky}, n);
    QByteArray out(qsizetype(n) * n, Qt::Uninitialized);
    for (qsizetype i = 0; i < out.size(); ++i) out[i] = three[i * 3];
    return out;
}

EdgeArea edgeArea(const QByteArray &mask, int mw, int mh, const Cut &cut, const QSize &picture)
{
    EdgeArea a;
    const auto *m = reinterpret_cast<const uchar *>(mask.constData());
    int x0 = mw, x1 = -1, y0 = mh, y1 = -1;
    for (int y = 0; y < mh; ++y)
        for (int x = 0; x < mw; ++x)
            if (m[qsizetype(y) * mw + x] > 127) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    if (x1 < 0 || cut.isNull()) return a;
    const double kx = cut.w / mw, ky = cut.h / mh;
    // How far the edge may be from where the mask has it: the mask's model sees the object
    // (which fills about half of its square) on 256 places; two of them each way.
    const double band = std::clamp(std::max((x1 - x0 + 1) * kx, (y1 - y0 + 1) * ky) / 64, 5.0, 40.0), room = 3 * band + 16;
    const double l = std::max(0.0, std::floor(cut.x + x0 * kx - room)), t = std::max(0.0, std::floor(cut.y + y0 * ky - room));
    const double r = std::min(double(picture.width()), std::ceil(cut.x + (x1 + 1) * kx + room)), b = std::min(double(picture.height()), std::ceil(cut.y + (y1 + 1) * ky + room));
    if (r - l < 1 || b - t < 1) return a;
    a.cut = {l, t, r - l, b - t};
    const double k = std::min(1.0, 2048 / std::max(a.cut.w, a.cut.h));
    a.w = std::max(1, int(std::lround(a.cut.w * k)));
    a.h = std::max(1, int(std::lround(a.cut.h * k)));
    // the mask there, linear between its places
    const auto places = [](double from, double step, int n, double first, double each, int size) {
        std::vector<std::pair<int, float>> out;
        for (int i = 0; i < n; ++i) {
            const double u = (from + (i + 0.5) * step - first) / each - 0.5;
            out.emplace_back(int(std::floor(u)), float(u - std::floor(u)));
            if (u < -0.5 || u > size - 0.5) out.back().first = -9;
        }
        return out;
    };
    const auto px = places(l, a.cut.w / a.w, a.w, cut.x, kx, mw), py = places(t, a.cut.h / a.h, a.h, cut.y, ky, mh);
    const auto at = [&](int x, int y) { return float(m[qsizetype(std::clamp(y, 0, mh - 1)) * mw + std::clamp(x, 0, mw - 1)]); };
    a.known.assign(size_t(a.w) * size_t(a.h), 0.f);
    std::vector<int> count(a.known.size(), 0);
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x) {
            const auto [ix, fx] = px[size_t(x)];
            const auto [iy, fy] = py[size_t(y)];
            if (ix == -9 || iy == -9) continue;
            const float v = (at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) + (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy;
            count[size_t(y) * size_t(a.w) + size_t(x)] = v > 127.5f;
        }
    // how many of the places around belong to it: all, none, or it is not known
    const int reach = std::max(2, int(std::lround(band * k)));
    const auto sums = [reach](int n, auto &&get, auto &&set) {
        std::vector<int> run(size_t(n) + 1, 0);
        for (int i = 0; i < n; ++i) run[size_t(i) + 1] = run[size_t(i)] + get(i);
        for (int i = 0; i < n; ++i) set(i, run[size_t(std::min(n, i + reach + 1))] - run[size_t(std::max(0, i - reach))]);
    };
    const auto cell = [&](int x, int y) -> int & { return count[size_t(y) * size_t(a.w) + size_t(x)]; };
    for (int y = 0; y < a.h; ++y) sums(a.w, [&](int i) { return cell(i, y); }, [&](int i, int v) { cell(i, y) = v; });
    for (int x = 0; x < a.w; ++x) sums(a.h, [&](int i) { return cell(x, i); }, [&](int i, int v) { cell(x, i) = v; });
    const auto span = [reach](int i, int n) { return std::min(n, i + reach + 1) - std::max(0, i - reach); };
    for (int y = 0; y < a.h; ++y)
        for (int x = 0; x < a.w; ++x) {
            const int c = cell(x, y);
            a.known[size_t(y) * size_t(a.w) + size_t(x)] = c == 0 ? 0.f : c == span(x, a.w) * span(y, a.h) ? 1.f : 0.5f;
        }
    return a;
}

QList<QPoint> edgeTiles(const EdgeArea &a)
{
    const auto starts = [](int n) {
        QList<int> l;
        for (int v = 0;; v += kEdgeTile * 3 / 4) {
            l << std::max(0, std::min(v, n - kEdgeTile));
            if (v + kEdgeTile >= n) return l;
        }
    };
    QList<QPoint> out;
    if (a.known.empty()) return out;
    for (const int y : starts(a.h))
        for (const int x : starts(a.w)) {
            bool open = false;
            for (int j = y; !open && j < std::min(a.h, y + kEdgeTile); ++j) {
                const auto row = a.known.begin() + ptrdiff_t(j) * a.w;
                open = std::find(row + x, row + std::min(a.w, x + kEdgeTile), 0.5f) != row + std::min(a.w, x + kEdgeTile);
            }
            if (open) out << QPoint(x, y);
        }
    return out;
}

Mask place(const float *values, int nx, int ny, const Cut &cut, const QSize &picture)
{
    const QSize s = workSize(picture);
    Mask m{s.width(), s.height(), std::vector<float>(size_t(s.width()) * size_t(s.height()), -20.f)};
    const double kx = double(picture.width()) / m.w, ky = double(picture.height()) / m.h;
    for (int y = 0; y < m.h; ++y) {
        const double v = ((y + 0.5) * ky - cut.y) / cut.h * ny - 0.5;
        if (v < -0.5 || v > ny - 0.5) continue;
        const int y0 = std::clamp(int(std::floor(v)), 0, ny - 1), y1 = std::min(y0 + 1, ny - 1);
        const float fy = float(std::clamp(v - y0, 0.0, 1.0));
        for (int x = 0; x < m.w; ++x) {
            const double u = ((x + 0.5) * kx - cut.x) / cut.w * nx - 0.5;
            if (u < -0.5 || u > nx - 0.5) continue;
            const int x0 = std::clamp(int(std::floor(u)), 0, nx - 1), x1 = std::min(x0 + 1, nx - 1);
            const float fx = float(std::clamp(u - x0, 0.0, 1.0));
            const float *a = values + ptrdiff_t(y0) * nx, *b = values + ptrdiff_t(y1) * nx;
            m.v[size_t(y) * m.w + x] = (a[x0] * (1 - fx) + a[x1] * fx) * (1 - fy) + (b[x0] * (1 - fx) + b[x1] * fx) * fy;
        }
    }
    return m;
}

namespace {
// The square for an object that reaches over rx, ry (picture pixels)
double room(const QPointF &rx, const QPointF &ry, const QSize &picture)
{
    const double longer = std::max(picture.width(), picture.height()), unit = longer / 1920;
    return std::min(std::max(std::max(rx.y() - rx.x(), ry.y() - ry.x()) * 2.4 + 64 * unit, 384 * unit), longer);
}
// Where the counts begin and end, without the outermost hundredth: stray spots do not count.
QPointF reach(const std::vector<int> &c, int all, double k)
{
    double a = 0, b = double(c.size());
    int n = 0;
    for (size_t i = 0; i < c.size(); ++i) { n += c[i]; if (n > all * 0.01) { a = double(i); break; } }
    n = 0;
    for (size_t i = c.size(); i-- > 0;) { n += c[i]; if (n > all * 0.01) { b = double(i) + 1; break; } }
    return {a * k, b * k};
}
} // namespace

Cut follow(const QByteArray &mask, int n, const Cut &now, const QSize &picture)
{
    std::vector<int> cols(size_t(n), 0), rows(size_t(n), 0);
    int all = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) if (uchar(mask[qsizetype(y) * n + x]) > 127) { ++cols[size_t(x)]; ++rows[size_t(y)]; ++all; }
    if (all < 20) return {};
    const QPointF rx = reach(cols, all, now.w / n) + QPointF(now.x, now.x), ry = reach(rows, all, now.h / n) + QPointF(now.y, now.y);
    double s = room(rx, ry, picture);
    s = s > now.w * 0.75 && s < now.w * 1.25 ? now.w : now.w + (s - now.w) / 2;
    return {(rx.x() + rx.y() - s) / 2, (ry.x() + ry.y() - s) / 2, s, s};
}

Cut wider(const Cut &c, const QSize &picture)
{
    const double s = std::max(c.w, std::min(c.w * 1.15, double(std::max(picture.width(), picture.height()))));
    return {c.x + (c.w - s) / 2, c.y + (c.h - s) / 2, s, s};
}

Cut around(const Mask &m, const QSize &picture, const Cut &old)
{
    const int all = m.area();
    if (all < 20) return {};
    std::vector<int> cols(size_t(m.w), 0), rows(size_t(m.h), 0);
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < m.w; ++x) if (m.at(x, y)) { ++cols[size_t(x)]; ++rows[size_t(y)]; }
    const QPointF rx = reach(cols, all, double(picture.width()) / m.w), ry = reach(rows, all, double(picture.height()) / m.h);
    const double s = room(rx, ry, picture);
    const double cx = (rx.x() + rx.y()) / 2, cy = (ry.x() + ry.y()) / 2;
    if (!old.isNull() && s > old.w * 0.8 && s < old.w * 1.25
        && std::max(std::abs(cx - old.x - old.w / 2), std::abs(cy - old.y - old.h / 2)) <= 0.12 * s) return old;
    return {cx - s / 2, cy - s / 2, s, s};
}

QList<QPointF> corners(const Mask &m)
{
    int x0 = m.w, x1 = -1, y0 = m.h, y1 = -1;
    for (int y = 0; y < m.h; ++y)
        for (int x = 0; x < m.w; ++x)
            if (m.at(x, y)) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    if (x1 < 0) return {};
    return {{double(x0) / m.w, double(y0) / m.h}, {double(x1 + 1) / m.w, double(y1 + 1) / m.h}};
}

double score(const Mask &m, const QList<Click> &clicks, const Mask &before, bool like)
{
    if (clicks.isEmpty()) return 0;
    const int r = std::max(1, m.w / 380);                        // a click at the edge counts for both sides
    int right = 0;
    for (const Click &c : clicks) {
        const int cx = std::clamp(int(c.x * m.w), 0, m.w - 1), cy = std::clamp(int(c.y * m.h), 0, m.h - 1);
        bool good = false;
        for (int y = std::max(0, cy - r); y <= std::min(m.h - 1, cy + r) && !good; ++y)
            for (int x = std::max(0, cx - r); x <= std::min(m.w - 1, cx + r) && !good; ++x) good = m.at(x, y) == c.add;
        right += good;
    }
    double s = 3.0 * right / double(clicks.size());
    if (before.v.size() == m.v.size() && !before.v.empty()) {
        int both = 0, any = 0, old = 0;
        for (size_t i = 0; i < m.v.size(); ++i) {
            const bool a = m.v[i] > 0, b = before.v[i] > 0;
            both += a && b; any += a || b; old += b;
        }
        s += 2.0 * both / std::max(1, clicks.last().add && !like ? old : any);
    }
    return s;
}

static double shareAround(const Mask &m, const Click &c)       // of the pixels at the click
{
    const int r = std::max(1, m.w / 380);
    const int cx = std::clamp(int(c.x * m.w), 0, m.w - 1), cy = std::clamp(int(c.y * m.h), 0, m.h - 1);
    int in = 0, all = 0;
    for (int y = std::max(0, cy - r); y <= std::min(m.h - 1, cy + r); ++y)
        for (int x = std::max(0, cx - r); x <= std::min(m.w - 1, cx + r); ++x) { ++all; in += m.at(x, y); }
    return double(in) / all;
}
static double shared(const Mask &m, const Mask &before)        // how much of `before` is in m
{
    if (m.v.size() != before.v.size()) return 0;
    int both = 0, old = 0;
    for (size_t i = 0; i < m.v.size(); ++i) { const bool b = before.v[i] > 0; old += b; both += b && m.v[i] > 0; }
    return old ? double(both) / old : 0;
}

bool heedsClick(const Mask &m, const Mask &before, const Click &away)
{
    return shareAround(m, away) < 0.5 && shared(m, before) >= 0.85;
}

int partToCut(const QList<Mask> &parts, const QList<float> &certain, const Mask &before, const QList<Click> &clicks)
{
    int best = -1;
    for (int i = 0; i < parts.size() && i < certain.size() && !clicks.isEmpty(); ++i) {
        const Mask &p = parts[i];
        if (shareAround(p, clicks.last()) == 0 || shared(p, before) >= 0.75) continue;
        if (std::any_of(clicks.begin(), clicks.end(), [&p](const Click &c) { return c.add && shareAround(p, c) > 0.5; })) continue;
        if (best < 0 || certain[i] > certain[best]) best = i;
    }
    return best;
}

void cutAway(Mask *m, const Mask &part)
{
    if (m->v.size() != part.v.size()) return;
    const int w = m->w, h = m->h, whole = m->area();
    for (size_t i = 0; i < m->v.size(); ++i) m->v[i] = std::min(m->v[i], -part.v[i]);
    // what is left of its outline: small or thin pieces that touch it
    std::vector<char> seen(m->v.size(), 0);
    std::vector<int> piece;
    for (size_t s = 0; s < m->v.size(); ++s) {
        if (seen[s] || !(m->v[s] > 0)) continue;
        piece.assign(1, int(s));
        seen[s] = 1;
        bool touches = false, solid = false;
        for (size_t k = 0; k < piece.size(); ++k) {
            const int x = piece[k] % w, y = piece[k] / w;
            int full = 0;
            for (int b = std::max(0, y - 2); b <= std::min(h - 1, y + 2); ++b)
                for (int a = std::max(0, x - 2); a <= std::min(w - 1, x + 2); ++a) {
                    const size_t i = size_t(b) * size_t(w) + size_t(a);
                    touches = touches || part.v[i] > 0;
                    full += m->v[i] > 0;
                    if (std::abs(a - x) <= 1 && std::abs(b - y) <= 1 && !seen[i] && m->v[i] > 0) { seen[i] = 1; piece.push_back(int(i)); }
                }
            solid = solid || full == 25;
        }
        if (touches && double(piece.size()) < (solid ? 0.02 : 0.15) * whole) for (const int i : piece) m->v[size_t(i)] = -std::abs(m->v[size_t(i)]);
    }
}

void join(Mask *m, const Mask &with)
{
    if (m->v.size() == with.v.size()) for (size_t i = 0; i < m->v.size(); ++i) m->v[i] = std::max(m->v[i], with.v[i]);
}

std::vector<float> certainty(const QByteArray &g)
{
    float t[256];
    for (int i = 0; i < 256; ++i) { const float p = (float(i) + 0.5f) / 256; t[i] = std::log(p / (1 - p)); }
    std::vector<float> out(static_cast<size_t>(g.size()));
    for (size_t i = 0; i < out.size(); ++i) out[i] = t[uchar(g[qsizetype(i)])];
    return out;
}

Mask fromGray(const QImage &g)
{
    Mask m{g.width(), g.height(), {}};
    m.v.reserve(size_t(m.w) * size_t(m.h));
    for (int y = 0; y < m.h; ++y) {
        const std::vector<float> row = certainty(QByteArray::fromRawData(reinterpret_cast<const char *>(g.constScanLine(y)), m.w));
        m.v.insert(m.v.end(), row.begin(), row.end());
    }
    return m;
}

QImage gray(const Mask &m)
{
    QImage out(m.w, m.h, QImage::Format_Grayscale8);
    for (int y = 0; y < m.h; ++y) {
        uchar *o = out.scanLine(y);
        for (int x = 0; x < m.w; ++x) o[x] = uchar(std::lround(255 / (1 + std::exp(-std::clamp(m.v[size_t(y) * m.w + x], -30.f, 30.f)))));
    }
    return out;
}

QImage coloured(const Mask &mask, bool invert, QRgb tint)
{
    const int w = mask.w, h = mask.h;
    const std::vector<float> &v = mask.v;
    QImage out(w, h, QImage::Format_ARGB32_Premultiplied);
    const int line = std::max(1, w / 640);
    for (int y = 0; y < h; ++y) {
        QRgb *o = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const float m = v[size_t(y) * w + x];
            bool edge = false;
            if (m > 0.5f)
                for (const auto &[dx, dy] : {std::pair{line, 0}, {-line, 0}, {0, line}, {0, -line}}) {
                    const int a = x + dx, b = y + dy;
                    edge = edge || (a >= 0 && b >= 0 && a < w && b < h && v[size_t(b) * w + a] <= 0.5f);
                }
            const float k = invert ? 1 - m : m;
            o[x] = edge ? qRgba(255, 255, 255, 255) : qPremultiply(qRgba(qRed(tint), qGreen(tint), qBlue(tint), int(std::lround(k * 115))));
        }
    }
    return out;
}

} // namespace MaskMath
