#include "PictureParts.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "AiModels.h"
#include "AiWorkerHost.h"
#include "MaskMath.h"
#include "MaskStore.h"

#include <QDebug>
#include <QFileInfo>
#include <QMutex>
#include <QQuickImageProvider>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kPictures = 60;                       // how many are remembered
constexpr int kTimeoutMs = 300000;                  // a big model on the processor, loading included
constexpr float kMean[3] = {.485f, .456f, .406f}, kDev[3] = {.229f, .224f, .225f};
constexpr int kPartsSize = 512, kDepthSize = 518;   // the models see the whole picture as a square

// The classes of ADE20K that are not "everything else".
constexpr int kSky[] = {2};
constexpr int kRoad[] = {6, 11, 13, 46, 52, 54, 91, 94};    // road, sidewalk, earth, sand, path, runway, dirt track, land
constexpr int kMoving[] = {12, 20, 76, 80, 83, 90, 102, 103, 116, 126, 127};   // person, car, boat, bus, truck, airplane, van, ship, motorbike, animal, bicycle

int partOf(int c)
{
    const auto in = [c](const auto &l) { return std::find(std::begin(l), std::end(l), c) != std::end(l); };
    return in(kSky) ? 0 : in(kRoad) ? 1 : in(kMoving) ? 2 : 3;
}

// Where the middle of pixel i of n lies among m values: the two beside it and how near the second one is.
struct Between { int a, b; float t; };
std::vector<Between> between(int n, int m)
{
    std::vector<Between> l(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float x = std::clamp((float(i) + .5f) * float(m) / float(n) - .5f, 0.f, float(m - 1));
        const int a = int(x);
        l[size_t(i)] = {a, std::min(a + 1, m - 1), x - float(a)};
    }
    return l;
}
float value(const std::vector<float> &v, int w, const Between &x, const Between &y)
{
    const auto at = [&](int i, int k) { return v[size_t(k) * size_t(w) + size_t(i)]; };
    return (at(x.a, y.a) * (1 - x.t) + at(x.b, y.a) * x.t) * (1 - y.t) + (at(x.a, y.b) * (1 - x.t) + at(x.b, y.b) * x.t) * y.t;
}

class Provider : public QQuickImageProvider
{
public:
    explicit Provider(std::function<QImage(const QString &)> get) : QQuickImageProvider(QQuickImageProvider::Image), m_get(std::move(get)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        QImage img = m_get(id);
        if (img.isNull()) { img = QImage(1, 1, QImage::Format_ARGB32_Premultiplied); img.fill(Qt::transparent); }
        if (size) *size = img.size();
        return img;
    }
private:
    std::function<QImage(const QString &)> m_get;
};
} // namespace

struct PictureParts::Kept {
    QMutex mutex;
    QHash<int, std::shared_ptr<const Found>> found;
};

QString PictureParts::Job::key(bool withDepth) const
{
    return path + QLatin1Char('\n') + QString::number(std::llround(time * 1000)) + QLatin1Char('\n') + parts + (withDepth ? QLatin1Char('\n') + depth : QString());
}

PictureParts::PictureParts(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_store(std::move(store)), m_kept(std::make_shared<Kept>())
{
    m_pool.setMaxThreadCount(2);
}

PictureParts::~PictureParts()
{
    m_stop = true;
    m_pool.waitForDone();
}

// ---- the arithmetic ---------------------------------------------------------

bool PictureParts::group(const float *scores, int classes, int w, int h, Found *to)
{
    if (classes != 150 || w < 2 || h < 2) return false;
    const size_t n = size_t(w) * size_t(h);
    to->w = w;
    to->h = h;
    for (auto &s : to->score) s.assign(n, -INFINITY);
    for (int c = 0; c < classes; ++c) {
        std::vector<float> &s = to->score[partOf(c)];
        const float *v = scores + size_t(c) * n;
        for (size_t i = 0; i < n; ++i) s[i] = std::max(s[i], v[i]);
    }
    return true;
}

// The model's numbers have no unit: larger = nearer. The sky and single odd values do not count for the scale.
void PictureParts::setDepth(const float *depth, int w, int h, Found *to)
{
    const size_t n = size_t(w) * size_t(h);
    if (w < 2 || h < 2) return;
    std::vector<float> land;
    const std::vector<Between> xs = between(w, to->w), ys = between(h, to->h);
    for (int y = 0; y < h; y += 2)
        for (int x = 0; x < w; x += 2) {
            const Between &bx = xs[size_t(x)], &by = ys[size_t(y)];
            const size_t at = size_t(by.a) * size_t(to->w) + size_t(bx.a);
            bool sky = true;
            for (int p = 1; p < 4; ++p) sky = sky && to->score[0][at] > to->score[p][at];
            if (!sky) land.push_back(depth[size_t(y) * size_t(w) + size_t(x)]);
        }
    if (land.size() < 50) return;
    const auto rank = [&land](double q) {
        const auto i = land.begin() + std::ptrdiff_t(q * double(land.size() - 1));
        std::nth_element(land.begin(), i, land.end());
        return *i;
    };
    const float lo = rank(.02), hi = rank(.98), span = std::max(1e-6f, hi - lo);
    to->dw = w;
    to->dh = h;
    to->near.resize(n);
    for (size_t i = 0; i < n; ++i) to->near[i] = std::clamp((depth[i] - lo) / span, 0.f, 1.f);
}

QImage PictureParts::draw(const Found &f, int shown, const QList<QPair<int, QImage>> &corrections, QList<double> *share)
{
    if (f.w < 2 || f.picture.isEmpty()) return {};
    const QSize size = f.picture.scaled(960, 960, Qt::KeepAspectRatio);
    const int W = std::max(2, size.width()), H = std::max(2, size.height());
    const std::vector<Between> xs = between(W, f.w), ys = between(H, f.h);
    std::vector<uchar> part(size_t(W) * size_t(H));
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            int best = 3;
            float most = -INFINITY;
            for (int p = 0; p < 4; ++p) {
                const float v = value(f.score[p], f.w, xs[size_t(x)], ys[size_t(y)]);
                if (v > most) { most = v; best = p; }
            }
            part[size_t(y) * size_t(W) + size_t(x)] = uchar(best);
        }
    for (const auto &[p, mask] : corrections) {
        if (mask.isNull() || p < 0 || p > 3) continue;
        const QImage m = mask.convertToFormat(QImage::Format_Grayscale8).scaled(W, H, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
        for (int y = 0; y < H; ++y) {
            const uchar *l = m.constScanLine(y);
            for (int x = 0; x < W; ++x) if (l[x] > 127) part[size_t(y) * size_t(W) + size_t(x)] = uchar(p);
        }
    }
    // sky, road, vehicle; everything else: near yellow-green, far blue-green (without distances: green)
    constexpr int colour[4][3] = {{74, 158, 255}, {240, 176, 48}, {255, 106, 94}, {76, 208, 108}};
    constexpr float nearest[3] = {200, 240, 60}, farthest[3] = {20, 120, 130};
    const bool distances = !f.near.empty();
    const std::vector<Between> dx = distances ? between(W, f.dw) : std::vector<Between>(), dy = distances ? between(H, f.dh) : std::vector<Between>();
    QImage out(W, H, QImage::Format_ARGB32_Premultiplied);
    qint64 count[4] = {};
    for (int y = 0; y < H; ++y) {
        auto *l = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * size_t(W) + size_t(x);
            const int p = part[i];
            ++count[p];
            if (!(shown >> p & 1)) { l[x] = 0; continue; }
            int c[3] = {colour[p][0], colour[p][1], colour[p][2]};
            if (p == 3 && distances) {
                const float t = value(f.near, f.dw, dx[size_t(x)], dy[size_t(y)]);
                for (int k = 0; k < 3; ++k) c[k] = int(farthest[k] + (nearest[k] - farthest[k]) * t);
            }
            // the line between two parts is clearer
            const bool edge = (x > 0 && part[i - 1] != p) || (x + 1 < W && part[i + 1] != p) || (y > 0 && part[i - size_t(W)] != p) || (y + 1 < H && part[i + size_t(W)] != p);
            l[x] = qPremultiply(qRgba(c[0], c[1], c[2], edge ? 230 : 105));
        }
    }
    if (share) { share->clear(); for (const qint64 n : count) *share << double(n) / (double(W) * H); }
    return out;
}

// ---- the pictures -----------------------------------------------------------

QQuickImageProvider *PictureParts::createProvider()
{
    return new Provider([kept = m_kept, store = m_store](const QString &text) {
        const QString id = QUrl::fromPercentEncoding(text.toUtf8());        // (the corrections' names have slashes)
        const int a = int(id.indexOf(QLatin1Char('/'))), b = int(id.indexOf(QLatin1Char('/'), a + 1));
        if (a < 0 || b < 0) return QImage();
        std::shared_ptr<const Found> f;
        { const QMutexLocker l(&kept->mutex); f = kept->found.value(id.left(a).toInt()); }
        if (!f) return QImage();
        QList<QPair<int, QImage>> corrections;
        for (const QString &c : id.mid(b + 1).split(QLatin1Char('|'), Qt::SkipEmptyParts))
            corrections << qMakePair(c.section(QLatin1Char('='), 0, 0).toInt(), store->gray(c.section(QLatin1Char('='), 1)));
        return draw(*f, id.mid(a + 1, b - a - 1).toInt(), corrections);
    });
}

QVariantMap PictureParts::at(const QString &path, double time, const QString &parts, const QString &depth) const
{
    const Job j{path, parts, depth, time};
    auto e = m_entries.constFind(j.key());
    if (e == m_entries.constEnd()) return {};
    if (!e->error.isEmpty()) return {{QStringLiteral("error"), e->error}};
    return {{QStringLiteral("id"), e->id}, {QStringLiteral("depth"), !e->found->near.empty()}, {QStringLiteral("share"), e->share}};
}

void PictureParts::look(const QString &path, double time, const QString &parts, const QString &depth)
{
    m_want = Job{path.startsWith(QLatin1String("file:")) ? QUrl(path).toLocalFile() : path, parts, depth, time};
    if (!m_running) QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}

template <typename T> void PictureParts::background(std::function<T()> work, std::function<void(T)> then)
{
    m_pool.start([this, work = std::move(work), then = std::move(then)] {
        auto r = std::make_shared<T>(work());
        if (!m_stop) QMetaObject::invokeMethod(this, [r, then] { then(std::move(*r)); }, Qt::QueuedConnection);
    });
}

void PictureParts::pump()
{
    if (m_running || m_want.path.isEmpty()) return;
    const Job j = m_want;
    m_want = {};
    const auto e = m_entries.constFind(j.key());
    if (e != m_entries.constEnd() && e->error.isEmpty() && (e->depthTried || !m_models->isReady(j.depth))) return;
    m_running = true;
    emit changed();
    if (!m_models->isReady(j.parts)) { failed(j, QStringLiteral("The model is not downloaded (Settings > AI > Models).")); return; }
    if (!QFileInfo::exists(j.path)) { failed(j, QStringLiteral("The media file is not there.")); return; }
    QStringList hw;
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) hw = m_backend->thumbnailDecodeElements();
    struct Read { QImage picture; QString error; };
    background<Read>([this, j, hw] {
        Read r;
        // what the hardware decoder refuses the processor may still read
        for (const QStringList &use : hw.isEmpty() ? QList<QStringList>{hw} : QList<QStringList>{hw, {}}) {
            bool clamped = false;
            MediaFrames::Reader reader(j.path, use, [this] { return bool(m_stop); });
            r.picture = reader.at(j.time, &clamped);
            r.error = reader.error();
            if (!r.picture.isNull() || m_stop) break;
        }
        return r;
    }, [this, j](Read r) {
        if (r.picture.isNull()) { failed(j, QStringLiteral("The picture cannot be read: ") + r.error); return; }
        // the same with another choice for the distance: only that is missing
        for (auto e = m_entries.constBegin(); e != m_entries.constEnd(); ++e)
            if (e->found && e.key().startsWith(j.key(false) + QLatin1Char('\n'))) {
                auto f = std::make_shared<Found>(*e->found);
                f->near.clear();
                put(j, f, j.depth.isEmpty());
                depth(j, r.picture);
                return;
            }
        parts(j, r.picture);
    });
}

static QByteArray square(const QImage &p, int n) { return MaskMath::pixels(p, {0, 0, double(p.width()), double(p.height())}, n, kMean, kDev); }

void PictureParts::parts(const Job &j, const QImage &picture)
{
    background<QByteArray>([picture] { return square(picture, kPartsSize); }, [this, j, picture](QByteArray data) {
        m_worker->submit(j.parts, {{QStringLiteral("pixel_values"), QStringLiteral("f32"), {1, 3, kPartsSize, kPartsSize}, data}}, this, [this, j, picture](const AiResult &r) {
            if (!r.ok) { failed(j, r.error); return; }
            background<std::shared_ptr<Found>>([r, size = picture.size()]() -> std::shared_ptr<Found> {
                const AiTensor *t = r.outputs.isEmpty() ? nullptr : &r.outputs.first();
                auto f = std::make_shared<Found>();
                f->picture = size;
                if (!t || t->type != QLatin1String("f32") || t->shape.size() != 4 || t->data.size() != AiMessage::bytesOf(t->type, t->shape)
                    || !group(reinterpret_cast<const float *>(t->data.constData()), int(t->shape[1]), int(t->shape[3]), int(t->shape[2]), f.get())) return nullptr;
                return f;
            }, [this, j, picture](std::shared_ptr<Found> f) {
                if (!f) { failed(j, QStringLiteral("The model's answer cannot be used.")); return; }
                put(j, f, j.depth.isEmpty());
                depth(j, picture);
            });
        }, kTimeoutMs);
    });
}

void PictureParts::depth(const Job &j, const QImage &picture)
{
    // (another picture is wanted already: that one first)
    if (j.depth.isEmpty() || !m_models->isReady(j.depth) || !m_want.path.isEmpty()) { over(); return; }
    background<QByteArray>([picture] { return square(picture, kDepthSize); }, [this, j](QByteArray data) {
        m_worker->submit(j.depth, {{QStringLiteral("pixel_values"), QStringLiteral("f32"), {1, 3, kDepthSize, kDepthSize}, data}}, this, [this, j](const AiResult &r) {
            const auto e = m_entries.constFind(j.key());
            const AiTensor *t = r.ok && !r.outputs.isEmpty() ? &r.outputs.first() : nullptr;
            if (!r.ok) qWarning().noquote() << "PictureParts: no distances:" << r.error;
            if (!t || e == m_entries.constEnd() || t->type != QLatin1String("f32") || t->shape.size() != 3 || t->data.size() != AiMessage::bytesOf(t->type, t->shape)) { over(); return; }
            background<std::shared_ptr<Found>>([was = e->found, t = *t] {
                auto f = std::make_shared<Found>(*was);
                setDepth(reinterpret_cast<const float *>(t.data.constData()), int(t.shape[2]), int(t.shape[1]), f.get());
                return f;
            }, [this, j](std::shared_ptr<Found> f) { put(j, f, true); over(); });
        }, kTimeoutMs);
    });
}

void PictureParts::put(const Job &j, std::shared_ptr<const Found> f, bool depthTried)
{
    const QString key = j.key();
    Entry e;
    e.id = m_next++;
    e.found = f;
    e.depthTried = depthTried;
    QList<double> share;
    draw(*f, 0, {}, &share);
    for (const double s : share) e.share << s;
    const QMutexLocker l(&m_kept->mutex);
    m_kept->found.insert(e.id, f);
    m_kept->found.remove(m_entries.value(key).id);
    m_entries.insert(key, e);
    m_order.removeAll(key);
    m_order << key;
    while (m_order.size() > kPictures) m_kept->found.remove(m_entries.take(m_order.takeFirst()).id);
    ++m_revision;
    QMetaObject::invokeMethod(this, &PictureParts::changed, Qt::QueuedConnection);
}

void PictureParts::failed(const Job &j, const QString &why)
{
    qWarning().noquote() << "PictureParts:" << why;
    Entry e;
    e.error = why;
    m_entries.insert(j.key(), e);
    m_order.removeAll(j.key());
    m_order << j.key();
    ++m_revision;
    over();
}

void PictureParts::over()
{
    m_running = false;
    emit changed();
    QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}
