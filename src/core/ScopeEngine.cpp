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

// intensity 0..1 -> 0..255 with a soft knee so single pixels stay visible
inline int shade(unsigned count, double ref)
{
    if (!count) return 0;
    const double i = std::sqrt(double(count) / ref);
    return int(std::min(1.0, i) * 255.0 + 0.5);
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

ScopeEngine::Result ScopeEngine::compute(const QImage &src)
{
    Result res;
    if (src.isNull() || src.format() != QImage::Format_RGBA8888) return res;
    const int step = std::max(1, (src.width() + kMaxW - 1) / kMaxW);
    const int W = src.width() / step, H = src.height() / step;
    if (W < 1 || H < 1) return res;
    res.width = W;
    res.height = H;

    std::vector<unsigned> wf(size_t(W) * 256, 0), pr(size_t(W) * 3 * 256, 0);
    std::vector<unsigned> vs(256 * 256, 0);
    std::vector<unsigned> hist(4 * 256, 0);       // R, G, B, luma

    for (int y = 0; y < H; ++y) {
        const uchar *row = src.constScanLine(y * step + step / 2 >= src.height() ? src.height() - 1
                                                                                  : y * step + step / 2);
        for (int x = 0; x < W; ++x) {
            const uchar *p = row + (size_t(x) * step + step / 2) * 4;
            const int r = p[0], g = p[1], b = p[2];
            const double Y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            const int yi = clamp255(int(Y + 0.5));
            wf[size_t(x) * 256 + yi]++;
            pr[size_t(x) * 256 + r]++;
            pr[size_t(W + x) * 256 + g]++;
            pr[size_t(2 * W + x) * 256 + b]++;
            // Rec.709 Cb/Cr in [-0.5, 0.5] -> 0..255 (full chroma range = image edge)
            const double cb = (b - Y) / 1.8556 / 255.0, cr = (r - Y) / 1.5748 / 255.0;
            const int ux = clamp255(int(128.0 + cb * 256.0)), uy = clamp255(int(127.0 - cr * 256.0));
            vs[size_t(uy) * 256 + ux]++;
            hist[r]++; hist[256 + g]++; hist[512 + b]++; hist[768 + yi]++;
        }
    }
    const double N = double(W) * H;

    // waveform: x = picture column, y = level (255 at the top)
    {
        QImage img(W, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(4.0, H / 4.0);
        for (int x = 0; x < W; ++x)
            for (int v = 0; v < 256; ++v) {
                const int s = shade(wf[size_t(x) * 256 + v], ref);
                if (s) put(img, x, 255 - v, s * 200 / 255, s, s * 200 / 255);
            }
        res.waveform = img;
    }
    // parade: three panels side by side
    {
        QImage img(W * 3, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(4.0, H / 4.0);
        for (int c = 0; c < 3; ++c)
            for (int x = 0; x < W; ++x)
                for (int v = 0; v < 256; ++v) {
                    const int s = shade(pr[size_t(c * W + x) * 256 + v], ref);
                    if (!s) continue;
                    const int hi = s, lo = s / 4;
                    put(img, c * W + x, 255 - v, c == 0 ? hi : lo, c == 1 ? hi : lo, c == 2 ? hi : lo);
                }
        res.parade = img;
    }
    // vectorscope: 256x256, +Cb right, +Cr up
    {
        QImage img(256, 256, QImage::Format_RGB32);
        img.fill(Qt::black);
        const double ref = std::max(2.0, N / 1500.0);
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x) {
                const int s = shade(vs[size_t(y) * 256 + x], ref);
                if (s) put(img, x, y, s * 200 / 255, s, s * 200 / 255);
            }
        res.vectorscope = img;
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

QVariantMap ScopeEngine::imageStats(const QString &kind) const
{
    QImage img;
    {
        QMutexLocker l(&m_shared->mutex);
        const auto &r = m_shared->result;
        img = kind == QLatin1String("waveform") ? r.waveform
            : kind == QLatin1String("parade") ? r.parade
            : kind == QLatin1String("vectorscope") ? r.vectorscope : r.histogram;
    }
    QVariantMap m;
    double lit = 0, sx = 0, sy = 0, sum = 0;
    for (int y = 0; y < img.height(); ++y) {
        const auto *p = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const int v = qRed(p[x]) + qGreen(p[x]) + qBlue(p[x]);
            if (!v) continue;
            lit += 1; sx += x; sy += y; sum += v;
        }
    }
    m[QStringLiteral("lit")] = lit;
    m[QStringLiteral("meanX")] = lit > 0 ? sx / lit / img.width() : 0.0;
    m[QStringLiteral("meanY")] = lit > 0 ? sy / lit / img.height() : 0.0;
    m[QStringLiteral("sum")] = sum;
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
    QThreadPool::globalInstance()->start([shared, frame, rb, self]() {
        QElapsedTimer ct;
        ct.start();
        Result r = ScopeEngine::compute(frame);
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
