#include "ScopeEngine.h"
#include "TimelineEngine.h"

#include <QThreadPool>
#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int kMaxW = 512;
constexpr int kHistH = 160;

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

// Count -> 0..255. Log mapping against a "dense" reference count, a floor so
// a single sample is still visible, a gamma lift and the user's brightness:
// sparse (colour bars: a few bins hold everything) and dense (natural
// pictures: counts of 1..5 per bin) images both read well.
inline int shade(unsigned count, double ref, double gain)
{
    if (!count) return 0;
    double t = std::log1p(double(count)) / std::log1p(ref);
    t = std::min(1.0, t);
    t = 0.40 + 0.60 * t;                 // floor: any sample is at least 40 %
    t = std::pow(t, 0.6) * 1.35 * gain;     // dense, bright like Resolve
    return int(std::min(1.0, t) * 255.0 + 0.5);
}

// Widens thin traces: every sample also lights the (2r+1)^2 block around it,
// the value dropping by `fall` per step of distance.
std::vector<unsigned char> glow(const std::vector<unsigned char> &in, int w, int h, int r, double fall)
{
    std::vector<unsigned char> out(in);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const int v = in[size_t(y) * w + x];
            if (!v) continue;
            for (int dy = -r; dy <= r; ++dy)
                for (int dx = -r; dx <= r; ++dx) {
                    const int xx = x + dx, yy = y + dy;
                    if (!dx && !dy) continue;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
                    const int d = std::max(std::abs(dx), std::abs(dy));
                    const int n = int(v * (1.0 - fall * d));
                    unsigned char &o = out[size_t(yy) * w + xx];
                    if (o < n) o = (unsigned char)n;
                }
        }
    return out;
}

void put(QImage &img, int x, int y, int r, int g, int b)
{
    auto *p = reinterpret_cast<QRgb *>(img.scanLine(y)) + x;
    *p = qRgb(clamp255(r), clamp255(g), clamp255(b));
}

class ScopeProvider : public QQuickImageProvider
{
public:
    explicit ScopeProvider(std::shared_ptr<ScopeEngine::Shared> s)
        : QQuickImageProvider(QQuickImageProvider::Image), m_shared(std::move(s)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        const QString kind = id.section(QLatin1Char('/'), 0, 0);
        QImage img;
        {
            QMutexLocker l(&m_shared->mutex);
            const auto &r = m_shared->result;
            if (kind == QLatin1String("waveform")) img = r.waveform;
            else if (kind == QLatin1String("parade")) img = r.parade;
            else if (kind == QLatin1String("vectorscope")) img = r.vectorscope;
            else if (kind == QLatin1String("histogram")) img = r.histogram;
            else if (kind == QLatin1String("cie")) img = r.cie;
        }
        if (img.isNull()) {                      // nothing yet: a black 1x1
            img = QImage(1, 1, QImage::Format_RGB32);
            img.fill(Qt::black);
        }
        if (size) *size = img.size();
        return img;
    }
private:
    std::shared_ptr<ScopeEngine::Shared> m_shared;
};

} // namespace

ScopeEngine::Result ScopeEngine::compute(const QImage &src, double gain)
{
    Result res;
    if (src.isNull() || src.format() != QImage::Format_RGBA8888) return res;
    const int step = std::max(1, (src.width() + kMaxW - 1) / kMaxW);
    const int W = src.width() / step, H = src.height() / step;
    if (W < 1 || H < 1) return res;
    res.width = W;
    res.height = H;

    std::vector<unsigned> wf(size_t(W) * 256, 0), pr(size_t(W) * 3 * 256, 0);
    std::vector<unsigned> wfc(size_t(W) * 3 * 256, 0);   // RGB overlay waveform: per channel
    std::vector<unsigned> vs(256 * 256, 0);
    std::vector<unsigned> hist(4 * 256, 0);       // R, G, B, luma
    std::vector<unsigned> cie(256 * 256, 0);      // CIE 1931 xy, both axes 0..0.9
    // R'G'B' (Rec.709 primaries, 2.4 power) -> linear, per 8-bit code
    static const std::vector<float> lin = [] {
        std::vector<float> t(256);
        for (int i = 0; i < 256; ++i) t[size_t(i)] = float(std::pow(i / 255.0, 2.4));
        return t;
    }();

    for (int y = 0; y < H; ++y) {
        const uchar *row = src.constScanLine(y * step + step / 2 >= src.height() ? src.height() - 1
                                                                                  : y * step + step / 2);
        for (int x = 0; x < W; ++x) {
            const uchar *p = row + (size_t(x) * step + step / 2) * 4;
            const int r = p[0], g = p[1], b = p[2];
            const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const int yi = clamp255(int(Y + 0.5));
            wf[size_t(x) * 256 + yi]++;
            wfc[size_t(x) * 256 + r]++; wfc[size_t(W + x) * 256 + g]++; wfc[size_t(2 * W + x) * 256 + b]++;
            pr[size_t(x) * 256 + r]++;
            pr[size_t(W + x) * 256 + g]++;
            pr[size_t(2 * W + x) * 256 + b]++;
            // Rec.709 Cb/Cr in [-0.5, 0.5] -> 0..255 (full chroma range = image edge)
            const double cb = (b - Y) / 1.8556 / 255.0, cr = (r - Y) / 1.5748 / 255.0;
            const int ux = clamp255(int(128.0 + cb * 256.0)), uy = clamp255(int(127.0 - cr * 256.0));
            vs[size_t(uy) * 256 + ux]++;
            {
                const double rl = lin[size_t(r)], gl = lin[size_t(g)], bl = lin[size_t(b)];
                const double X = 0.4124 * rl + 0.3576 * gl + 0.1805 * bl;
                const double Yl = 0.2126 * rl + 0.7152 * gl + 0.0722 * bl;
                const double Z = 0.0193 * rl + 0.1192 * gl + 0.9505 * bl;
                const double sum = X + Yl + Z;
                if (sum > 1e-4) {
                    const int cx = int(X / sum / 0.9 * 255.0 + 0.5), cy = int(Yl / sum / 0.9 * 255.0 + 0.5);
                    if (cx >= 0 && cx < 256 && cy >= 0 && cy < 256) cie[size_t(255 - cy) * 256 + cx]++;
                }
            }
            hist[r]++; hist[256 + g]++; hist[512 + b]++; hist[768 + yi]++;
        }
    }
    const double N = double(W) * H;

    // waveform: x = picture column, y = level (255 at the top); the R, G and B
    // traces are overlaid in their own colours (white where they coincide)
    {
        QImage img(W, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(8.0, H / 2.0);
        std::vector<unsigned char> pl[3];
        for (int c = 0; c < 3; ++c) {
            std::vector<unsigned char> in(size_t(W) * 256, 0);
            for (int x = 0; x < W; ++x)
                for (int v = 0; v < 256; ++v)
                    in[size_t(255 - v) * W + x] = (unsigned char)shade(wfc[size_t(c * W + x) * 256 + v], ref, gain);
            pl[c] = glow(in, W, 256, 1, 0.3);
        }
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < W; ++x) {
                const size_t i = size_t(y) * W + x;
                if (pl[0][i] | pl[1][i] | pl[2][i]) put(img, x, y, pl[0][i], pl[1][i], pl[2][i]);
            }
        res.waveform = img;
    }
    // parade: three panels side by side (a quarter of the columns each: the picture is
    // shown small, thin traces must survive the scaling)
    {
        const int PW = std::max(1, W / 4);
        QImage img(PW * 3, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(8.0, 2.0 * H);
        std::vector<unsigned> acc(size_t(PW) * 3 * 256, 0);
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < W; ++x) {
                const int xx = std::min(PW - 1, x / 4);
                for (int v = 0; v < 256; ++v) acc[size_t(c * PW + xx) * 256 + v] += pr[size_t(c * W + x) * 256 + v];
            }
        std::vector<unsigned char> in(size_t(PW) * 3 * 256, 0);
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < PW; ++x)
                for (int v = 0; v < 256; ++v)
                    in[size_t(255 - v) * PW * 3 + c * PW + x] = (unsigned char)shade(acc[size_t(c * PW + x) * 256 + v], ref, gain);
        const auto g = glow(in, PW * 3, 256, 1, 0.3);
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < PW * 3; ++x) {
                const int s = g[size_t(y) * PW * 3 + x];
                if (!s) continue;
                const int c = x / PW, lo = s / 4;
                put(img, x, y, c == 0 ? s : lo, c == 1 ? s : lo, c == 2 ? s : lo);
            }
        res.parade = img;
    }
    // vectorscope: 256x256, +Cb right, +Cr up
    {
        QImage img(256, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(4.0, N / 4000.0);
        std::vector<unsigned char> in(256 * 256, 0);
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x)
                in[size_t(y) * 256 + x] = (unsigned char)shade(vs[size_t(y) * 256 + x], ref, gain);
        const auto g = glow(in, 256, 256, 2, 0.2);     // dots of a sparse image: 5 px blobs
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x) {
                const int s = g[size_t(y) * 256 + x];
                if (s) put(img, x, y, s * 200 / 255, s, s * 200 / 255);
            }
        res.vectorscope = img;
    }
    // CIE 1931 chromaticity: x right, y up, both 0..0.9 (graticule drawn by QML)
    {
        QImage img(256, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(4.0, N / 5000.0);
        std::vector<unsigned char> in(256 * 256, 0);
        for (int i = 0; i < 256 * 256; ++i) in[size_t(i)] = (unsigned char)shade(cie[size_t(i)], ref, gain);
        const auto g = glow(in, 256, 256, 2, 0.2);
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x) {
                const int s = g[size_t(y) * 256 + x];
                if (s) put(img, x, y, s, s * 230 / 255, s * 120 / 255);
            }
        res.cie = img;
    }
    // histogram: R/G/B filled and added, luma as a white line
    {
        QImage img(256, kHistH, QImage::Format_RGB32);
        img.fill(Qt::black);
        unsigned mx = 1;
        for (int c = 0; c < 4; ++c)
            for (int v = 1; v < 255; ++v) mx = std::max(mx, hist[size_t(c) * 256 + v]);
        for (int x = 0; x < 256; ++x) {
            for (int c = 0; c < 3; ++c) {
                const int h = int(std::min(1.0, double(hist[size_t(c) * 256 + x]) / mx) * (kHistH - 1) + 0.5);
                for (int k = 0; k < h; ++k) {
                    auto *p = reinterpret_cast<QRgb *>(img.scanLine(kHistH - 1 - k)) + x;
                    const int r = qRed(*p) + (c == 0 ? 190 : 0), g = qGreen(*p) + (c == 1 ? 190 : 0),
                              b = qBlue(*p) + (c == 2 ? 190 : 0);
                    *p = qRgb(clamp255(r), clamp255(g), clamp255(b));
                }
            }
            const int h = int(std::min(1.0, double(hist[768 + x]) / mx) * (kHistH - 1) + 0.5);
            if (h > 0) put(img, x, kHistH - 1 - h, 255, 255, 255);
        }
        res.histogram = img;
    }
    return res;
}

ScopeEngine::ScopeEngine(QObject *parent)
    : QObject(parent), m_shared(std::make_shared<Shared>())
{
    m_clock.start();
    m_timer.setInterval(40);
    m_timer.setTimerType(Qt::CoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &ScopeEngine::poll);
}

ScopeEngine::~ScopeEngine()
{
    m_timer.stop();
    while (m_busy.load()) QThread::msleep(2);
}

QQuickImageProvider *ScopeEngine::createProvider()
{
    return new ScopeProvider(m_shared);
}

bool ScopeEngine::saveImage(const QString &kind, const QString &path) const
{
    QImage img;
    {
        QMutexLocker l(&m_shared->mutex);
        const auto &r = m_shared->result;
        img = kind == QLatin1String("waveform") ? r.waveform
            : kind == QLatin1String("parade") ? r.parade
            : kind == QLatin1String("vectorscope") ? r.vectorscope : kind == QLatin1String("cie") ? r.cie : r.histogram;
    }
    return !img.isNull() && img.save(path);
}

QVariantMap ScopeEngine::imageStats(const QString &kind) const
{
    QImage img;
    {
        QMutexLocker l(&m_shared->mutex);
        const auto &r = m_shared->result;
        img = kind == QLatin1String("waveform") ? r.waveform
            : kind == QLatin1String("parade") ? r.parade
            : kind == QLatin1String("vectorscope") ? r.vectorscope : kind == QLatin1String("cie") ? r.cie : r.histogram;
    }
    QVariantMap m;
    double lit = 0, sx = 0, sy = 0, sum = 0;
    int peak = 0;
    double dsum = 0;      // summed distance from the D65 point of the CIE image (px)
    for (int y = 0; y < img.height(); ++y) {
        const auto *p = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const int v = qRed(p[x]) + qGreen(p[x]) + qBlue(p[x]);
            if (!v) continue;
            lit += 1; sx += x; sy += y; sum += v;
            dsum += std::hypot(x - 88.6, y - 161.8);
            peak = std::max(peak, std::max(qRed(p[x]), std::max(qGreen(p[x]), qBlue(p[x]))));
        }
    }
    m[QStringLiteral("lit")] = lit;
    m[QStringLiteral("meanX")] = lit > 0 ? sx / lit / img.width() : 0.0;
    m[QStringLiteral("meanY")] = lit > 0 ? sy / lit / img.height() : 0.0;
    m[QStringLiteral("sum")] = sum;
    m[QStringLiteral("peak")] = peak;
    m[QStringLiteral("d65dist")] = lit > 0 ? dsum / lit : 0.0;   // mean distance of lit pixels from D65 (CIE image)
    m[QStringLiteral("w")] = img.width();
    m[QStringLiteral("h")] = img.height();
    return m;
}

void ScopeEngine::setActive(bool on)
{
    if (m_active == on) return;
    m_active = on;
    if (on && m_engine) {
        m_lastPts = -2;                 // first poll reads a frame
        m_timer.start();
    } else {
        m_timer.stop();
    }
    emit activeChanged();
}

void ScopeEngine::setEngine(TimelineEngine *e)
{
    if (m_engine == e) return;
    m_engine = e;
    if (m_active && e) { m_lastPts = -2; m_timer.start(); }
    else m_timer.stop();
    emit engineChanged();
}

void ScopeEngine::setBrightness(double b)
{
    b = std::clamp(b, 0.25, 4.0);
    if (qFuzzyCompare(b, m_brightness)) return;
    m_brightness = b;
    m_lastPts = -2;                     // the next poll recomputes the same frame
    emit brightnessChanged();
}

void ScopeEngine::touch()
{
    if (!m_active) return;
    m_dirtyMs = m_clock.elapsed();
}

void ScopeEngine::poll()
{
    ++m_polls;
    if (!m_active || !m_engine) return;
    const qint64 pts = m_engine->lastCanvasPtsNs();
    if (pts < 0) return;
    const qint64 now = m_clock.elapsed();
    const bool changed = pts != m_lastPts;
    // a re-render of the same PTS takes a moment to reach the sink
    const bool dirty = m_dirtyMs >= 0 && now - m_dirtyMs >= 120;
    if (!changed && !dirty) return;
    const qint64 gap = m_engine->isPlaying() ? 200 : (dirty && !changed ? 100 : 0);
    if (now - m_lastUpdateMs < gap) return;
    if (m_busy.load()) return;          // drop: the worker is still on the last one

    QImage frame;
    qint64 framePts = pts;
    QElapsedTimer t;
    t.start();
    if (!m_engine->copyLastCanvasFrame(&frame, &framePts, nullptr)) return;
    const double rb = t.nsecsElapsed() / 1e6;
    m_lastPts = framePts;
    m_dirtyMs = -1;
    m_lastUpdateMs = now;
    m_busy = true;
    auto shared = m_shared;
    QPointer<ScopeEngine> self(this);
    const double gain = m_brightness;
    QThreadPool::globalInstance()->start([shared, frame, rb, self, gain]() {
        QElapsedTimer ct;
        ct.start();
        Result r = ScopeEngine::compute(frame, gain);
        const double cms = ct.nsecsElapsed() / 1e6;
        {
            QMutexLocker l(&shared->mutex);
            shared->result = r;
        }
        const int w = frame.width();
        if (self) {
            QMetaObject::invokeMethod(self.data(), [self, rb, cms, w]() {
                if (!self) return;
                ++self->m_revision;
                ++self->m_updates;
                self->m_srcW = w;
                self->m_readbackMs = rb;
                self->m_computeMs = cms;
                self->m_readbackSum += rb;
                self->m_computeSum += cms;
                self->m_busy = false;
                emit self->revisionChanged();
            }, Qt::QueuedConnection);
        }
    });
}
