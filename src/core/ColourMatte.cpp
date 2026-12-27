#include "ColourMatte.h"
#include "NodeThumbs.h"
#include "gl/gstgradeq3.h"

#include <QCoreApplication>
#include <QThreadPool>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

struct Row { bool on = false; double a = 0, b = 0, c = 0, d = 0; };   // hue: centre, width, soft left, right; others: low, high, lsoft, hsoft

struct Win {
    int type = 0;                  // 0 linear, 1 circle, 2 polygon, 3 curve, 4 gradient
    bool invert = false;
    double pan = 50, tilt = 50, size = 50, aspect = 50, rotate = 0, opacity = 100, soft = 5;
    double sides[4] = {5, 5, 5, 5}, softIn = 0;     // linear: top, bottom, left, right; polygon / curve: inside the edge
    std::vector<std::pair<double, double>> pts;
};

struct Params {
    int mode = 0;                  // 0 hsl, 1 rgb, 2 lum, 3 3d
    bool invert = false;
    Row hue, sat, lum, red, green, blue;
    double blackClip = 0, whiteClip = 100, blur = 0;
    std::vector<Win> wins;
    GccQ3 q3{};
    bool qualActive() const {
        if (mode == 3) return q3.added > 0;
        if (mode == 0) return hue.on || sat.on || lum.on;
        if (mode == 1) return red.on || green.on || blue.on;
        if (mode == 2) return lum.on;
        return false;
    }
};

double num(const QVariant &v, double def) { bool ok = false; double d = v.toDouble(&ok); return ok ? d : def; }

Row hueRow(const QVariantMap &m)
{
    Row r; r.on = m.value("on").toBool();
    r.a = num(m.value("center"), 0); r.b = num(m.value("width"), 0); r.c = r.d = num(m.value("soft"), 0);
    const double sym = std::clamp(num(m.value("sym"), 0), -100.0, 100.0) / 100;
    if (sym > 0) r.c *= 1 - sym; else r.d *= 1 + sym;      // left, right
    return r;
}
Row rangeRow(const QVariantMap &m)
{
    Row r; r.on = m.value("on").toBool();
    r.a = num(m.value("low"), 0); r.b = num(m.value("high"), 100); r.c = num(m.value("lsoft"), 0); r.d = num(m.value("hsoft"), 0);
    return r;
}

void parse3d(GccQ3 *o, const QVariantMap &d)
{
    const QString kind = d.value("kind").toString();
    gcc_q3_begin(o, kind == "soft" ? 1 : kind == "tight" ? 2 : kind == "luma" ? 3 : 0, num(d.value("tol"), 20),
                 num(d.value("low"), 20), num(d.value("high"), 20), num(d.value("lsoft"), 20), num(d.value("hsoft"), 20));
    for (const QVariant &sv : d.value("strokes").toList()) {
        const QVariantMap s = sv.toMap();
        if (!s.value("on", true).toBool()) continue;
        for (const QVariant &cv : s.value("colors").toList()) {
            const QVariantList c = cv.toList();
            if (c.size() < 3) continue;
            const double rgb[3] = {c[0].toDouble(), c[1].toDouble(), c[2].toDouble()};
            gcc_q3_add(o, rgb, s.value("sub").toBool(), num(d.value("soft"), 20), d.value("adaptive", true).toBool(),
                       num(d.value("x"), 0), num(d.value("y"), 0), num(d.value("angle"), 0));
        }
    }
}

Params parse(const QVariantMap &q, const QVariantList &windows)
{
    Params p;
    const QString mode = q.value("mode").toString();
    p.mode = mode == "rgb" ? 1 : mode == "lum" ? 2 : mode == "3d" ? 3 : 0;
    p.invert = q.value("invert").toBool();
    if (p.mode == 3) parse3d(&p.q3, q.value("d3").toMap());
    p.hue = hueRow(q.value("hue").toMap());
    p.sat = rangeRow(q.value("sat").toMap());
    p.lum = rangeRow(q.value("lum").toMap());
    p.red = rangeRow(q.value("red").toMap());
    p.green = rangeRow(q.value("green").toMap());
    p.blue = rangeRow(q.value("blue").toMap());
    const QVariantMap f = q.value("finesse").toMap();
    p.blackClip = num(f.value("blackClip"), 0);
    p.whiteClip = num(f.value("whiteClip"), 100);
    p.blur = num(f.value("blurRadius"), 0);
    for (const QVariant &wv : windows) {
        const QVariantMap w = wv.toMap();
        if (!w.value("on").toBool()) continue;
        Win x;
        const QString t = w.value("type").toString();
        x.type = t == "circle" ? 1 : t == "polygon" ? 2 : t == "curve" ? 3 : t == "gradient" ? 4 : 0;
        x.invert = w.value("invert").toBool();
        x.pan = num(w.value("pan"), 50); x.tilt = num(w.value("tilt"), 50);
        x.size = num(w.value("size"), 50); x.aspect = num(w.value("aspect"), 50);
        x.rotate = num(w.value("rotate"), 0); x.opacity = num(w.value("opacity"), 100);
        const QVariantMap tr = w.value("track").toMap();       // on top of its own values (WindowTrack.js)
        x.pan += num(tr.value("x"), 0); x.tilt += num(tr.value("y"), 0);
        x.size *= num(tr.value("s"), 1); x.rotate += num(tr.value("r"), 0);
        x.soft = num(w.value("soft1"), 0);
        const bool own = w.value("softSides").toBool();
        const char *side[4] = {"soft1", "soft2", "soft3", "soft4"};    // top, bottom, left, right
        for (int i = 0; i < 4; ++i) x.sides[i] = own ? num(w.value(side[i]), 0) : x.soft;
        if (own && (x.type == 2 || x.type == 3)) { x.soft = num(w.value("outside"), 0); x.softIn = num(w.value("inside"), 0); }
        const QVariantList pts = w.value("points").toList();
        std::vector<std::pair<double, double>> raw;
        for (const QVariant &pv : pts) { const QVariantList pp = pv.toList(); if (pp.size() >= 2) raw.push_back({pp[0].toDouble(), pp[1].toDouble()}); }
        if (x.type == 3 && raw.size() >= 3) {           // the overlay's closed Catmull-Rom curve, as a polyline
            const int n = int(raw.size());
            auto P = [&](int j) { return raw[size_t(((j % n) + n) % n)]; };
            for (int j = 0; j < n; ++j) {
                auto p0 = P(j - 1), p1 = P(j), p2 = P(j + 1), p3 = P(j + 2);
                const double c1x = p1.first + (p2.first - p0.first) / 6, c1y = p1.second + (p2.second - p0.second) / 6;
                const double c2x = p2.first - (p3.first - p1.first) / 6, c2y = p2.second - (p3.second - p1.second) / 6;
                for (int s = 0; s < 10; ++s) {
                    const double t = s / 10.0, u = 1 - t;
                    x.pts.push_back({u * u * u * p1.first + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * p2.first,
                                     u * u * u * p1.second + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * p2.second});
                }
            }
        } else {
            x.pts = raw;
        }
        p.wins.push_back(x);
    }
    return p;
}

// rgb 0..1 -> hue (bar 0..100), saturation, luma (0..100)
void hsl(double r, double g, double b, double *h, double *s, double *l)
{
    const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), c = mx - mn;
    double hd = 0;
    if (c > 1e-9) {
        if (mx == r) hd = 60 * std::fmod((g - b) / c + 6, 6);
        else if (mx == g) hd = 60 * ((b - r) / c + 2);
        else hd = 60 * ((r - g) / c + 4);
    }
    *h = std::fmod(hd - 280 + 720, 360) / 3.6;
    const double L = (mx + mn) / 2;
    *s = c < 1e-9 ? 0 : 100 * std::min(1.0, c / (1 - std::fabs(2 * L - 1) + 1e-9));
    *l = 100 * std::clamp(0.2126 * r + 0.7152 * g + 0.0722 * b, 0.0, 1.0);
}

double rangeW(const Row &r, double v)
{
    if (v >= r.a && v <= r.b) return 1;
    if (v < r.a) return r.c > 0 ? std::max(0.0, 1 - (r.a - v) / r.c) : 0;
    return r.d > 0 ? std::max(0.0, 1 - (v - r.b) / r.d) : 0;
}
double hueDist(double a, double b) { double d = std::fabs(a - b); return std::min(d, 100 - d); }
double hueSide(double a, double b) { double d = a - b; return d > 50 ? d - 100 : d < -50 ? d + 100 : d; }
double hueW(const Row &r, double h)
{
    if (r.b >= 100) return 1;
    const double d = hueDist(h, r.a), half = r.b / 2;
    if (d <= half) return 1;
    const double soft = hueSide(h, r.a) < 0 ? r.c : r.d;
    return soft > 0 ? std::max(0.0, 1 - (d - half) / soft) : 0;
}

double qualW(const Params &p, double r, double g, double b)
{
    if (p.mode == 3) { const float c[3] = {float(r), float(g), float(b)}; return gcc_q3_at(&p.q3, c); }
    double h, s, l;
    hsl(r, g, b, &h, &s, &l);
    double w = 1;
    if (p.mode == 0) {
        if (p.hue.on) w *= hueW(p.hue, h);
        if (p.sat.on) w *= rangeW(p.sat, s);
        if (p.lum.on) w *= rangeW(p.lum, l);
    } else if (p.mode == 1) {
        if (p.red.on) w *= rangeW(p.red, r * 100);
        if (p.green.on) w *= rangeW(p.green, g * 100);
        if (p.blue.on) w *= rangeW(p.blue, b * 100);
    } else if (p.mode == 2) {
        if (p.lum.on) w *= rangeW(p.lum, l);
    }
    return w;
}

double segDist(double px, double py, double x1, double y1, double x2, double y2)
{
    const double dx = x2 - x1, dy = y2 - y1, L = dx * dx + dy * dy;
    const double t = L > 0 ? std::clamp(((px - x1) * dx + (py - y1) * dy) / L, 0.0, 1.0) : 0;
    return std::hypot(px - (x1 + t * dx), py - (y1 + t * dy));
}

// window weight at picture pixel (x, y) of a W x H picture - the WindowOverlay geometry
double winW(const Win &w, double x, double y, double W, double H)
{
    const double a = std::pow(2.0, (w.aspect - 50) / 25), hs = H * 0.25 * (w.size / 50);
    const double hw = hs * a, hh = hs / a, rot = -w.rotate * M_PI / 180;
    double soft = w.soft / 100 * H * 0.5;
    const double cx = w.pan / 100 * W, cy = (1 - w.tilt / 100) * H;
    const double dx = x - cx, dy = y - cy, c = std::cos(-rot), s = std::sin(-rot);
    const double lx = dx * c - dy * s, ly = dx * s + dy * c;
    double d = 0;                                          // distance outside the shape (0 inside)
    if (w.type == 4) {                                     // gradient: full on the arrow side (-y)
        double v = soft > 0.5 ? std::clamp(0.5 - ly / (2 * soft), 0.0, 1.0) : (ly <= 0 ? 1.0 : 0.0);
        v = w.invert ? 1 - v : v;
        return v * w.opacity / 100;
    } else if (w.type == 0) {
        const double sx = w.sides[lx < 0 ? 2 : 3] / 100 * H * 0.5, sy = w.sides[ly < 0 ? 0 : 1] / 100 * H * 0.5;
        const double ax = std::max(0.0, std::fabs(lx) - hw), ay = std::max(0.0, std::fabs(ly) - hh);
        d = std::hypot(ax > 0 ? (sx > 0.5 ? ax / sx : 1) : 0, ay > 0 ? (sy > 0.5 ? ay / sy : 1) : 0);
        soft = 1;                                          // d is in softness units here
    } else if (w.type == 1) {
        const double q = std::hypot(lx / std::max(hw, 1e-6), ly / std::max(hh, 1e-6));
        d = std::max(0.0, (q - 1) * std::sqrt(hw * hh));
    } else {
        const auto &P = w.pts;
        if (P.size() < 3) return 0;
        bool inside = false;
        double md = 1e18;
        const double kx = 2 * hw, ky = 2 * hh;
        for (size_t i = 0, j = P.size() - 1; i < P.size(); j = i++) {
            const double xi = P[i].first * kx, yi = P[i].second * ky, xj = P[j].first * kx, yj = P[j].second * ky;
            if (((yi > ly) != (yj > ly)) && (lx < (xj - xi) * (ly - yi) / (yj - yi + 1e-12) + xi)) inside = !inside;
            md = std::min(md, segDist(lx, ly, xi, yi, xj, yj));
        }
        const double in = w.softIn / 100 * H * 0.5;
        d = (inside ? -md : md) + in;
        soft += in;
    }
    double v = d <= 0 ? 1 : (soft > 0.5 ? std::max(0.0, 1 - d / soft) : 0);
    v = w.invert ? 1 - v : v;
    return v * w.opacity / 100;
}

double windowsW(const Params &p, double x, double y, double W, double H)
{
    double out = 1;                     // union: 1 - prod(1 - w)
    for (const Win &w : p.wins) out *= 1 - winW(w, x, y, W, H);
    return 1 - out;
}

double matte(const Params &p, double r, double g, double b, double x, double y, double W, double H)
{
    const bool qa = p.qualActive(), wa = !p.wins.empty();
    double m = 1;
    if (qa) {
        double q = qualW(p, r, g, b);
        const double lo = p.blackClip / 100, hi = std::max(lo + 1e-3, p.whiteClip / 100);
        q = std::clamp((q - lo) / (hi - lo), 0.0, 1.0);
        m = p.invert ? 1 - q : q;
    }
    if (wa) m *= windowsW(p, x, y, W, H);
    return m;
}

void boxBlur(std::vector<float> &m, int W, int H, int r)
{
    if (r < 1) return;
    std::vector<float> t(m.size());
    for (int y = 0; y < H; ++y) {
        double acc = 0; int n = 0;
        for (int x = -r; x < W + r; ++x) {
            const int xa = x + r, xr = x - r - 1;
            if (xa < W && xa >= 0) { acc += m[size_t(y) * W + xa]; ++n; }
            if (xr >= 0 && xr < W) { acc -= m[size_t(y) * W + xr]; --n; }
            if (x >= 0 && x < W) t[size_t(y) * W + x] = float(acc / std::max(1, n));
        }
    }
    for (int x = 0; x < W; ++x) {
        double acc = 0; int n = 0;
        for (int y = -r; y < H + r; ++y) {
            const int ya = y + r, yr = y - r - 1;
            if (ya < H && ya >= 0) { acc += t[size_t(ya) * W + x]; ++n; }
            if (yr >= 0 && yr < H) { acc -= t[size_t(yr) * W + x]; --n; }
            if (y >= 0 && y < H) m[size_t(y) * W + x] = float(acc / std::max(1, n));
        }
    }
}

// key: the node's key made by the grade element, same size as src (or null)
QImage highlight(const QImage &src, const QImage &key, const Params &p, bool bw)
{
    QImage img = src.width() > 960 ? src.scaledToWidth(960, Qt::SmoothTransformation) : src;
    img = img.convertToFormat(QImage::Format_RGBA8888);
    const int W = img.width(), H = img.height();
    std::vector<float> m(size_t(W) * H);
    const bool haveKey = !key.isNull();
    const QImage k = !haveKey || key.size() == img.size() ? key
                     : key.scaled(W, H, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    for (int y = 0; y < H; ++y) {
        const uchar *s = haveKey ? k.constScanLine(y) : img.constScanLine(y);
        for (int x = 0; x < W; ++x)
            m[size_t(y) * W + x] = haveKey ? s[4 * x] / 255.0f
                : float(matte(p, s[4 * x] / 255.0, s[4 * x + 1] / 255.0, s[4 * x + 2] / 255.0, x + 0.5, y + 0.5, W, H));
    }
    if (!haveKey) boxBlur(m, W, H, int(std::lround(p.blur * H / 1080.0)));
    QImage out(W, H, QImage::Format_RGB32);
    for (int y = 0; y < H; ++y) {
        const uchar *s = img.constScanLine(y);
        QRgb *o = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < W; ++x) {
            const float k = m[size_t(y) * W + x];
            if (bw) { const int v = int(std::lround(k * 255)); o[x] = qRgb(v, v, v); continue; }
            const float g = 128 * (1 - k);
            o[x] = qRgb(int(s[4 * x] * k + g), int(s[4 * x + 1] * k + g), int(s[4 * x + 2] * k + g));
        }
    }
    return out;
}

class MatteProvider : public QQuickImageProvider
{
public:
    explicit MatteProvider(std::shared_ptr<ColourMatte::Shared> s)
        : QQuickImageProvider(QQuickImageProvider::Image), m_shared(std::move(s)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        QImage img;
        { QMutexLocker l(&m_shared->mutex); img = id.startsWith(QLatin1String("key/")) ? m_shared->key : m_shared->image; }
        if (img.isNull()) { img = QImage(1, 1, QImage::Format_RGB32); img.fill(Qt::black); }
        if (size) *size = img.size();
        return img;
    }
private:
    std::shared_ptr<ColourMatte::Shared> m_shared;
};

struct Sample { double r, g, b, h, s, l; };

} // namespace

ColourMatte::ColourMatte(QObject *parent) : QObject(parent), m_shared(std::make_shared<Shared>())
{
    m_timer.setInterval(60);
    connect(&m_timer, &QTimer::timeout, this, &ColourMatte::poll);
}

void ColourMatte::setEngine(TimelineEngine *e)
{
    if (m_engine == e) return;
    if (m_engine) m_engine->disconnect(this);
    m_engine = e;
    if (e) connect(e, &TimelineEngine::gradeProbeChanged, this, &ColourMatte::updateKey);
    m_framePts = -2;
    emit engineChanged();
}

QQuickImageProvider *ColourMatte::createProvider() { return new MatteProvider(m_shared); }

void ColourMatte::setThumbKeys(const QString &clipId, const QVariantList &keys) { NodeThumbs::setKeys(clipId, keys); }

QImage ColourMatte::keyedThumb(const QImage &input, const QImage &output, const QVariantMap &q, const QVariantList &windows)
{
    const Params p = parse(q, windows);
    const QImage in = input.convertToFormat(QImage::Format_RGBA8888);
    QImage out = output.convertToFormat(QImage::Format_RGBA8888);
    const int W = in.width(), H = in.height();
    std::vector<float> m(size_t(W) * H);
    for (int y = 0; y < H; ++y) {
        const uchar *s = in.constScanLine(y);
        for (int x = 0; x < W; ++x)
            m[size_t(y) * W + x] = float(matte(p, s[4 * x] / 255.0, s[4 * x + 1] / 255.0, s[4 * x + 2] / 255.0, x + 0.5, y + 0.5, W, H));
    }
    boxBlur(m, W, H, int(std::lround(p.blur * H / 1080.0)));
    for (int y = 0; y < H; ++y) {
        uchar *o = out.scanLine(y);
        for (int x = 0; x < W; ++x) {
            const float k = m[size_t(y) * W + x], g = 128 * (1 - k);
            for (int c = 0; c < 3; ++c) o[4 * x + c] = uchar(std::lround(o[4 * x + c] * k + g));
        }
    }
    return out;
}

void ColourMatte::setProbe(const QString &clipId, const QString &nodeId)
{
    m_probeNode = nodeId;
    if (m_engine) m_engine->setGradeProbe(clipId, nodeId);
    m_dirty = true;
    updateKey();
}

void ColourMatte::updateKey()
{
    const QImage key = m_engine && !m_probeNode.isEmpty() ? m_engine->gradeProbeKey() : QImage();
    if (key.isNull() && m_keyNode.isEmpty()) return;
    m_keyNode = key.isNull() ? QString() : m_probeNode;
    { QMutexLocker l(&m_shared->mutex); m_shared->key = key; }
    ++m_keyRevision;
    emit keyChanged();
}

// probe picture of the probed node: -(rev + 10); else the monitor's pts
qint64 ColourMatte::frameKey() const
{
    if (!m_engine) return -2;
    int rev = 0;
    if (!m_probeNode.isEmpty() && m_engine->copyGradeProbe(nullptr, nullptr, &rev)) return -qint64(rev) - 10;
    return m_engine->lastCanvasPtsNs();
}

bool ColourMatte::grab()
{
    if (!m_engine) return false;
    const qint64 key = frameKey();
    if (key == m_framePts && !m_frame.isNull()) return true;
    QImage f;
    if (key <= -10) {
        if (!m_engine->copyGradeProbe(&f, nullptr, nullptr)) return false;
        m_frameIsProbe = true;
    } else {
        qint64 fp = key;
        if (!m_engine->copyLastCanvasFrame(&f, &fp, nullptr)) return false;
        m_frameIsProbe = false;
    }
    m_frame = f.convertToFormat(QImage::Format_RGBA8888);
    m_framePts = key;
    return !m_frame.isNull();
}

QVariantMap ColourMatte::sample(double nx, double ny, int r)
{
    QVariantMap out{{"ok", false}};
    if (!grab()) return out;
    const int W = m_frame.width(), H = m_frame.height();
    const int cx = std::clamp(int(nx * W), 0, W - 1), cy = std::clamp(int(ny * H), 0, H - 1);
    double sr = 0, sg = 0, sb = 0; int n = 0;
    for (int y = std::max(0, cy - r); y <= std::min(H - 1, cy + r); ++y) {
        const uchar *s = m_frame.constScanLine(y);
        for (int x = std::max(0, cx - r); x <= std::min(W - 1, cx + r); ++x) { sr += s[4 * x]; sg += s[4 * x + 1]; sb += s[4 * x + 2]; ++n; }
    }
    if (!n) return out;
    const double R = sr / n / 255, G = sg / n / 255, B = sb / n / 255;
    double h, s, l;
    hsl(R, G, B, &h, &s, &l);
    return {{"ok", true}, {"r", R}, {"g", G}, {"b", B}, {"hue", h}, {"sat", s}, {"lum", l}};
}

QVariantMap ColourMatte::levels()
{
    if (!grab()) return {{"ok", false}};
    struct Bin { double n = 0, r = 0, g = 0, b = 0; };
    std::vector<Bin> bins(256);
    double count = 0;
    for (int y = 0; y < m_frame.height(); ++y) {
        const uchar *s = m_frame.constScanLine(y);
        for (int x = 0; x < m_frame.width(); ++x, s += 4) {
            Bin &b = bins[std::clamp(int(0.2126 * s[0] + 0.7152 * s[1] + 0.0722 * s[2] + 0.5), 0, 255)];
            b.n += 1; b.r += s[0]; b.g += s[1]; b.b += s[2];
            count += 1;
        }
    }
    const double want = std::max(1.0, count * 0.005);
    const auto mean = [&](bool bright) {
        Bin a;
        for (int i = 0; i < 256 && a.n < want; ++i) {
            const Bin &b = bins[bright ? 255 - i : i];
            a.n += b.n; a.r += b.r; a.g += b.g; a.b += b.b;
        }
        return QVariantList{a.r / a.n / 255, a.g / a.n / 255, a.b / a.n / 255};
    };
    return {{"ok", count > 0}, {"black", mean(false)}, {"white", mean(true)}};
}

namespace {
QVariantMap row(double a, double b, double c, double d)
{
    return {{"on", true}, {"low", std::clamp(a, 0.0, 100.0)}, {"high", std::clamp(b, 0.0, 100.0)},
            {"lsoft", std::clamp(c, 0.0, 100.0)}, {"hsoft", std::clamp(d, 0.0, 100.0)}};
}
double r1(double v) { return std::round(v * 10) / 10; }
}

namespace {
struct Ax { const char *name; double Sample::*f; double pad, soft; };

// Picker -: the picked colours are taken out on ONE axis - the one where that
// costs the smallest part of the current range (Resolve narrows the range that
// separates them; cutting every axis would also lose the colours kept, e.g.
// green and yellow share saturation). Softness included: they end up at 0.
QVariantMap pickMinus(const QVariantMap &q, QVariantMap out, const std::vector<Sample> &S, const std::vector<Ax> &axes, const QString &mode)
{
    double best = 1e9; QString bestName; QVariantMap bestRow;
    for (const Ax &ax : axes) {
        const QVariantMap cur = q.value(ax.name).toMap();
        if (!cur.value("on").toBool()) continue;
        double lo = 1e9, hi = -1e9; for (auto &s : S) { lo = std::min(lo, s.*ax.f); hi = std::max(hi, s.*ax.f); }
        double cl = num(cur.value("low"), 0), ch = num(cur.value("high"), 100);
        const double cls = num(cur.value("lsoft"), 0), chs = num(cur.value("hsoft"), 0);
        if (hi < cl - cls || lo > ch + chs) return out;             // already outside on this axis: nothing to do
        const double span = std::max(1.0, ch - cl);
        double nl = cl, nh = ch;
        if (lo - cl > ch - hi) nh = lo - chs - 0.5; else nl = hi + cls + 0.5;
        const double cost = ((ch - cl) - std::max(0.0, nh - nl)) / span;
        if (cost < best) { best = cost; bestName = ax.name; bestRow = row(r1(nl), r1(std::max(nl, nh)), cls, chs); }
    }
    if (mode == "hsl" || mode.isEmpty()) {
        const QVariantMap cur = q.value("hue").toMap();
        if (cur.value("on").toBool()) {
            const double cc = num(cur.value("center"), 0), cw = num(cur.value("width"), 0), cs = num(cur.value("soft"), 0);
            double a = 1e9, b = -1e9;
            for (auto &s : S) { const double d = std::fmod(s.h - cc + 150, 100) - 50; a = std::min(a, d); b = std::max(b, d); }
            double L = -cw / 2, R = cw / 2;
            if (b < L - cs || a > R + cs) return out;
            if (a - L > R - b) R = a - cs - 0.5; else L = b + cs + 0.5;
            if (R < L) R = L;
            const double cost = (cw - (R - L)) / std::max(1.0, cw);
            if (cost < best) {
                best = cost; bestName = "hue";
                QVariantMap h = cur;
                h["center"] = r1(std::fmod(cc + (L + R) / 2 + 100, 100));
                h["width"] = r1(std::clamp(R - L, 0.0, 100.0));
                bestRow = h;
            }
        }
    }
    if (!bestName.isEmpty()) out[bestName] = bestRow;
    return out;
}
}

namespace {
// 3D: the line becomes one entry of the strokes list, with the few colours that
// span what it went over (each the farthest from those already taken).
QVariantMap pick3d(QVariantMap q, const std::vector<Sample> &S, const QVariantList &points, bool sub)
{
    constexpr int kColours = 8, kPoints = 24;
    struct C { double r, g, b, y, u, v; };
    std::vector<C> cs;
    C mean{};
    for (const Sample &s : S) {
        C c{s.r / 100, s.g / 100, s.b / 100, 0, 0, 0};
        c.y = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
        c.u = (c.b - c.y) / 1.8556; c.v = (c.r - c.y) / 1.5748;
        cs.push_back(c);
        for (double C::*f : {&C::y, &C::u, &C::v}) mean.*f += c.*f / double(S.size());
    }
    auto dist = [](const C &a, const C &b) { return std::hypot(a.u - b.u, a.v - b.v, 0.5 * (a.y - b.y)); };
    std::vector<double> d;
    for (const C &c : cs) d.push_back(dist(c, mean));
    size_t at = size_t(std::min_element(d.begin(), d.end()) - d.begin());       // first the one nearest to the average
    std::fill(d.begin(), d.end(), 1e9);
    QVariantList colours;
    const auto r3 = [](double v) { return std::round(v * 1000) / 1000; };
    while (true) {
        colours.append(QVariant(QVariantList{r3(cs[at].r), r3(cs[at].g), r3(cs[at].b)}));
        for (size_t i = 0; i < cs.size(); ++i) d[i] = std::min(d[i], dist(cs[i], cs[at]));
        at = size_t(std::max_element(d.begin(), d.end()) - d.begin());
        if (d[at] < 0.012 || colours.size() == kColours) break;
    }
    QVariantMap d3 = q.value("d3").toMap();
    QVariantList strokes = d3.value("strokes").toList();
    int used = int(colours.size());
    for (const QVariant &s : std::as_const(strokes)) used += int(s.toMap().value("colors").toList().size());
    if (used > GCC_Q3_MAX) return q;
    QVariantList line;
    const int n = int(points.size()), keep = std::min(n, kPoints);
    for (int i = 0; i < keep; ++i) {
        const QVariantList p = points[keep > 1 ? i * (n - 1) / (keep - 1) : 0].toList();
        if (p.size() >= 2) line.append(QVariant(QVariantList{r3(p[0].toDouble()), r3(p[1].toDouble())}));
    }
    strokes.append(QVariantMap{{"on", true}, {"sub", sub}, {"colors", colours}, {"points", line}});
    d3["strokes"] = strokes;
    q["d3"] = d3;
    return q;
}
}

QVariantMap ColourMatte::pick(const QVariantMap &q, const QVariantList &points, const QString &tool)
{
    // samples: every stroke point plus points every ~4 px between them, 5x5 averages
    std::vector<Sample> S;
    if (!grab()) return q;
    const double W = m_frame.width(), H = m_frame.height();
    std::vector<std::pair<double, double>> P;
    for (const QVariant &v : points) { const QVariantList p = v.toList(); if (p.size() >= 2) P.push_back({p[0].toDouble(), p[1].toDouble()}); }
    if (P.empty()) return q;
    std::vector<std::pair<double, double>> all{P[0]};
    for (size_t i = 1; i < P.size(); ++i) {
        const double d = std::hypot((P[i].first - P[i - 1].first) * W, (P[i].second - P[i - 1].second) * H);
        const int n = std::max(1, int(d / 4));
        for (int k = 1; k <= n; ++k) all.push_back({P[i - 1].first + (P[i].first - P[i - 1].first) * k / n,
                                                     P[i - 1].second + (P[i].second - P[i - 1].second) * k / n});
    }
    if (all.size() > 400) { std::vector<std::pair<double, double>> t; for (size_t i = 0; i < all.size(); i += all.size() / 400 + 1) t.push_back(all[i]); all = t; }
    for (auto &p : all) {
        const QVariantMap s = sample(p.first, p.second, 2);
        if (s.value("ok").toBool())
            S.push_back({s["r"].toDouble() * 100, s["g"].toDouble() * 100, s["b"].toDouble() * 100, s["hue"].toDouble(), s["sat"].toDouble(), s["lum"].toDouble()});
    }
    if (S.empty()) return q;

    QVariantMap out = q;
    const QString mode = q.value("mode").toString();
    if (mode == "3d") return pick3d(q, S, points, tool == "pickerMinus");
    auto span = [&](double Sample::*f, double *lo, double *hi) {
        *lo = 1e9; *hi = -1e9;
        for (auto &s : S) { *lo = std::min(*lo, s.*f); *hi = std::max(*hi, s.*f); }
    };
    // hue: the shortest arc holding every sample (largest gap left out)
    auto hueArc = [&](double *centre, double *width) {
        std::vector<double> h; for (auto &s : S) h.push_back(s.h);
        std::sort(h.begin(), h.end());
        double gap = h.front() + 100 - h.back(), start = h.front();
        for (size_t i = 1; i < h.size(); ++i) if (h[i] - h[i - 1] > gap) { gap = h[i] - h[i - 1]; start = h[i]; }
        *width = 100 - gap;
        *centre = std::fmod(start + *width / 2, 100);
    };
    double satMax = 0; for (auto &s : S) satMax = std::max(satMax, s.s);

    std::vector<Ax> axes;
    if (mode == "rgb") axes = {{"red", &Sample::r, 3, 6}, {"green", &Sample::g, 3, 6}, {"blue", &Sample::b, 3, 6}};
    else if (mode == "lum") axes = {{"lum", &Sample::l, 3, 6}};
    else axes = {{"sat", &Sample::s, 3, 6}, {"lum", &Sample::l, 3, 6}};

    const bool fresh = tool == "picker";
    for (const Ax &ax : axes) {
        double lo, hi; span(ax.f, &lo, &hi);
        QVariantMap cur = q.value(ax.name).toMap();
        const bool on = cur.value("on").toBool();
        double cl = num(cur.value("low"), 0), ch = num(cur.value("high"), 100), cls = num(cur.value("lsoft"), 0), chs = num(cur.value("hsoft"), 0);
        if (fresh || (!on && tool == "pickerPlus")) {
            out[ax.name] = row(r1(lo - ax.pad), r1(hi + ax.pad), ax.soft, ax.soft);
        } else if (!on) {
            continue;
        } else if (tool == "pickerPlus") {
            out[ax.name] = row(r1(std::min(cl, lo - ax.pad)), r1(std::max(ch, hi + ax.pad)), cls, chs);
        } else if (tool == "pickerMinus") {
            continue;                                               // below: one axis only
        } else if (tool == "featherPlus") {
            if (lo < cl) cls = std::max(cls, cl - lo + 1);
            if (hi > ch) chs = std::max(chs, hi - ch + 1);
            out[ax.name] = row(cl, ch, r1(cls), r1(chs));
        } else if (tool == "featherMinus") {
            if (lo < cl && lo > cl - cls) cls = std::max(0.0, cl - hi - 0.5 > 0 ? cl - hi - 0.5 : cl - lo - 0.5);
            if (hi > ch && hi < ch + chs) chs = std::max(0.0, lo - ch - 0.5 > 0 ? lo - ch - 0.5 : hi - ch - 0.5);
            out[ax.name] = row(cl, ch, r1(cls), r1(chs));
        }
    }
    if (mode == "hsl" || mode.isEmpty()) {
        QVariantMap cur = q.value("hue").toMap();
        const bool on = cur.value("on").toBool();
        double c, w; hueArc(&c, &w);
        if (fresh || (!on && tool == "pickerPlus")) {
            // a nearly neutral pick has no reliable hue: the hue range stays off
            if (satMax < 8) { QVariantMap h = cur; h["on"] = false; out["hue"] = h; }
            else out["hue"] = QVariantMap{{"on", true}, {"center", r1(c)}, {"width", r1(std::min(100.0, w + 3))}, {"soft", 4.0}, {"sym", num(cur.value("sym"), 0)}};
        } else if (on) {
            double cc = num(cur.value("center"), 0), cw = num(cur.value("width"), 0), cs = num(cur.value("soft"), 0);
            // the current arc [cc - cw/2, cc + cw/2] and the samples as offsets from cc in -50..50
            auto off = [&](double h) { double d = std::fmod(h - cc + 150, 100) - 50; return d; };
            double a = 1e9, b = -1e9; for (auto &s : S) { const double d = off(s.h); a = std::min(a, d); b = std::max(b, d); }
            double L = -cw / 2, R = cw / 2;
            if (tool == "pickerPlus") { L = std::min(L, a - 1.5); R = std::max(R, b + 1.5); }
            else if (tool == "pickerMinus") { /* below: one axis only */ }
            else if (tool == "featherPlus") { cs = std::max({cs, L - a + 1, b - R + 1}); }
            else if (tool == "featherMinus") { if (a < L || b > R) cs = std::max(0.0, std::min(cs, std::max(L - b, a - R) - 0.5)); }
            if (tool == "pickerMinus") return pickMinus(q, out, S, axes, mode);
            QVariantMap h = cur;
            h["center"] = r1(std::fmod(cc + (L + R) / 2 + 100, 100));
            h["width"] = r1(std::clamp(R - L, 0.0, 100.0));
            h["soft"] = r1(std::clamp(cs, 0.0, 50.0));
            out["hue"] = h;
        }
    }
    if (tool == "pickerMinus") return pickMinus(q, out, S, axes, mode);
    return out;
}

double ColourMatte::matteAt(double nx, double ny, const QVariantMap &q, const QVariantList &windows)
{
    const QVariantMap s = sample(nx, ny, 0);
    if (!s.value("ok").toBool()) return -1;
    const Params p = parse(q, windows);
    const double W = m_frame.width(), H = m_frame.height();
    return matte(p, s["r"].toDouble(), s["g"].toDouble(), s["b"].toDouble(), nx * W, ny * H, W, H);
}

void ColourMatte::setHighlight(const QString &mode, const QVariantMap &q, const QVariantList &windows)
{
    const QString md = mode == "colour" || mode == "bw" ? mode : QString();
    m_q = q;
    m_windows = windows;
    m_dirty = true;
    if (md != m_mode) {
        m_mode = md;
        ++m_revision;
        emit revisionChanged();
    }
    if (m_mode.isEmpty()) { m_timer.stop(); return; }
    if (!m_timer.isActive()) m_timer.start();
    poll();
}

void ColourMatte::poll()
{
    if (m_mode.isEmpty() || !m_engine || m_busy.load()) return;
    const qint64 pts = frameKey();
    if (!m_dirty && pts == m_lastPts) return;
    if (!grab()) return;
    m_lastPts = pts;
    m_dirty = false;
    m_busy = true;
    const QImage frame = m_frame;
    const QImage key = m_frameIsProbe ? m_engine->gradeProbeKey() : QImage();
    const Params p = parse(m_q, m_windows);
    const bool bw = m_mode == "bw";
    auto shared = m_shared;
    QPointer<ColourMatte> self(this);
    QThreadPool::globalInstance()->start([frame, key, p, bw, shared, self]() {
        QImage out = highlight(frame, key, p, bw);
        { QMutexLocker l(&shared->mutex); shared->image = out; }
        QMetaObject::invokeMethod(qApp, [self]() {
            if (!self) return;
            self->m_busy = false;
            ++self->m_revision;
            emit self->revisionChanged();
            if (self->m_dirty) self->poll();
        }, Qt::QueuedConnection);
    });
}
