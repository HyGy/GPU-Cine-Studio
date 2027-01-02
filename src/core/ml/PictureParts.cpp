#include "PictureParts.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "AiModels.h"
#include "AiWorkerHost.h"
#include "MaskMath.h"
#include "MaskStore.h"

#include <QColor>
#include <QDebug>
#include <QFileInfo>
#include <QMutex>
#include <QPainter>
#include <QQuickImageProvider>
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
constexpr int kPictures = 60;                       // how many are remembered
constexpr int kTimeoutMs = 300000;                  // a big model on the processor, loading included
constexpr float kMean[3] = {.485f, .456f, .406f}, kDev[3] = {.229f, .224f, .225f};
constexpr int kPartsSize = 512, kDepthSize = 518;   // the models see the whole picture as a square

constexpr int kParts = 10, kRest = 3, kWater = 4;
struct Kind { int part; const char *name; int colour[3]; std::vector<int> classes; };
// As they are listed, with the classes of ADE20K that belong to them; what is in none is "everything else".
const std::vector<Kind> kKinds = {
    {0, "Sky", {74, 158, 255}, {2}},
    {1, "Road", {240, 176, 48}, {6, 11, 13, 46, 52, 54, 91, 94}},       // road, sidewalk, earth, sand, path, runway, dirt track, land
    {2, "Vehicle or person", {255, 106, 94}, {12, 20, 76, 80, 83, 90, 102, 103, 116, 126, 127}},    // person, car, boat, bus, truck, airplane, van, ship, motorbike, animal, bicycle
    {kWater, "Water", {40, 225, 215}, {21, 26, 60, 104, 109, 113, 128}},        // water, sea, river, fountain, pool, waterfall, lake
    {8, "Bridge", {245, 245, 245}, {61, 140}},                          // bridge, pier
    {5, "Mountain", {176, 124, 255}, {16, 68}},                         // mountain, hill
    {9, "Rocks", {205, 165, 130}, {34}},
    {6, "Plants", {110, 215, 70}, {4, 9, 17, 29, 66, 72}},              // tree, grass, plant, field, flower, palm
    {7, "Buildings", {255, 140, 210}, {0, 1, 25, 32, 38, 48, 79, 84}},  // wall, building, house, fence, railing, skyscraper, hovel, tower
    {kRest, "Everything else", {160, 170, 180}, {}},
};

int partOf(int c)
{
    for (const Kind &k : kKinds) if (std::find(k.classes.begin(), k.classes.end(), c) != k.classes.end()) return k.part;
    return kRest;
}

// The mean of the (2r+1)^2 places around each one; at the edge of those there are.
std::vector<float> blurred(const std::vector<float> &v, int w, int h, int r)
{
    std::vector<float> t(v.size()), o(v.size());
    for (int y = 0; y < h; ++y) {
        const float *l = &v[size_t(y) * size_t(w)];
        double sum = 0;
        for (int x = 0; x < std::min(r, w); ++x) sum += l[x];
        for (int x = 0; x < w; ++x) {
            if (x + r < w) sum += l[x + r];
            if (x - r > 0) sum -= l[x - r - 1];
            t[size_t(y) * size_t(w) + size_t(x)] = float(sum / (std::min(w - 1, x + r) - std::max(0, x - r) + 1));
        }
    }
    std::vector<double> sum(static_cast<size_t>(w));
    const auto add = [&](int y, double by) { for (int x = 0; x < w; ++x) sum[size_t(x)] += by * double(t[size_t(y) * size_t(w) + size_t(x)]); };
    for (int y = 0; y < std::min(r, h); ++y) add(y, 1);
    for (int y = 0; y < h; ++y) {
        if (y + r < h) add(y + r, 1);
        if (y - r > 0) add(y - r - 1, -1);
        const int n = std::min(h - 1, y + r) - std::max(0, y - r) + 1;
        for (int x = 0; x < w; ++x) o[size_t(y) * size_t(w) + size_t(x)] = float(sum[size_t(x)] / n);
    }
    return o;
}

// A rough mask (0..1) drawn to the edges of the picture's brightness (the guided filter of He, Sun and Tang).
std::vector<float> guided(const std::vector<float> &light, const std::vector<float> &mask, int w, int h, int r, float even)
{
    const size_t n = light.size();
    std::vector<float> a(n), b(n);
    for (size_t i = 0; i < n; ++i) { a[i] = light[i] * mask[i]; b[i] = light[i] * light[i]; }
    const std::vector<float> ml = blurred(light, w, h, r), mm = blurred(mask, w, h, r), lm = blurred(a, w, h, r), ll = blurred(b, w, h, r);
    for (size_t i = 0; i < n; ++i) {
        a[i] = (lm[i] - ml[i] * mm[i]) / (ll[i] - ml[i] * ml[i] + even);
        b[i] = mm[i] - a[i] * ml[i];
    }
    a = blurred(a, w, h, r);
    b = blurred(b, w, h, r);
    for (size_t i = 0; i < n; ++i) a[i] = a[i] * light[i] + b[i];
    return a;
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

QVariantList PictureParts::kinds()
{
    QVariantList l;
    for (const Kind &k : kKinds)
        l << QVariantMap{{QStringLiteral("part"), k.part}, {QStringLiteral("name"), QString::fromLatin1(k.name)}, {QStringLiteral("colour"), QColor(k.colour[0], k.colour[1], k.colour[2]).name()}};
    return l;
}

bool PictureParts::name(const float *scores, int classes, int w, int h, const QImage &picture, Found *to)
{
    if (classes != 150 || w < 2 || h < 2 || picture.isNull()) return false;
    const size_t n = size_t(w) * size_t(h);
    std::vector<float> score[kParts];
    for (int c = 0; c < classes; ++c) {
        std::vector<float> &s = score[partOf(c)];
        const float *v = scores + size_t(c) * n;
        if (s.empty()) s.assign(v, v + n);
        else for (size_t i = 0; i < n; ++i) s[i] = std::max(s[i], v[i]);
    }
    std::vector<float> sky(n);
    size_t skies = 0;
    for (size_t i = 0; i < n; ++i) {
        bool best = true;
        for (int p = 1; p < kParts; ++p) best = best && score[0][i] > score[p][i];
        sky[i] = best ? 1.f : 0.f;
        skies += best;
    }
    const QImage small = picture.scaled(picture.size().scaled(960, 960, Qt::KeepAspectRatio).expandedTo({2, 2}), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
    const int W = small.width(), H = small.height();
    const std::vector<Between> xs = between(W, w), ys = between(H, h);
    std::vector<float> line;
    if (skies > 0 && skies < n) {
        std::vector<float> light(size_t(W) * size_t(H)), rough(light.size());
        for (int y = 0; y < H; ++y) {
            const auto *l = reinterpret_cast<const QRgb *>(small.constScanLine(y));
            for (int x = 0; x < W; ++x) {
                const size_t i = size_t(y) * size_t(W) + size_t(x);
                light[i] = float(qRed(l[x]) + qGreen(l[x]) + qBlue(l[x])) / 765.f;
                rough[i] = value(sky, w, xs[size_t(x)], ys[size_t(y)]);
            }
        }
        line = guided(light, rough, W, H, 10, 1e-4f);
    }
    to->w = W;
    to->h = H;
    to->part.resize(size_t(W) * size_t(H));
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * size_t(W) + size_t(x);
            int best = kRest;
            float most = -INFINITY;
            if (line.empty() ? skies > 0 : line[i] > .5f) best = 0;
            else for (int p = 1; p < kParts; ++p) {
                const float v = value(score[p], w, xs[size_t(x)], ys[size_t(y)]);
                if (v > most) { most = v; best = p; }
            }
            to->part[i] = uchar(best);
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
            if (to->part[size_t(by.a) * size_t(to->w) + size_t(bx.a)] != 0) land.push_back(depth[size_t(y) * size_t(w) + size_t(x)]);
        }
    if (land.size() < 50) return;
    const auto rank = [&land](double q) {
        const auto i = land.begin() + std::ptrdiff_t(q * double(land.size() - 1));
        std::nth_element(land.begin(), i, land.end());
        return *i;
    };
    const float lo = rank(.02), hi = std::max(1e-6f, rank(.98));
    to->dw = w;
    to->dh = h;
    to->near.resize(n);
    for (size_t i = 0; i < n; ++i) to->near[i] = std::max(0.f, depth[i] / hi);
    to->low = std::clamp(lo / hi, 0.f, .99f);
}

QImage PictureParts::draw(const Found &f, int shown, const QList<QPair<int, QImage>> &corrections, QList<double> *share)
{
    if (f.w < 2 || f.h < 2) return {};
    const int W = f.w, H = f.h;
    std::vector<uchar> part = f.part;
    for (const auto &[p, mask] : corrections) {
        if (mask.isNull() || p < 0 || p >= kParts) continue;
        const QImage m = mask.convertToFormat(QImage::Format_Grayscale8).scaled(W, H, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
        for (int y = 0; y < H; ++y) {
            const uchar *l = m.constScanLine(y);
            for (int x = 0; x < W; ++x) if (l[x] > 127) part[size_t(y) * size_t(W) + size_t(x)] = uchar(p);
        }
    }
    const bool withGrid = (shown & kGrid) && !f.near.empty() && !share;
    if ((shown & kNoColours) && !share) {
        if (withGrid) return grid(f, part, shown);
        QImage none(W, H, QImage::Format_ARGB32_Premultiplied);
        none.fill(Qt::transparent);
        return none;
    }
    int colour[kParts][3] = {};
    for (const Kind &k : kKinds) std::copy(k.colour, k.colour + 3, colour[k.part]);
    const bool distances = !f.near.empty();
    const std::vector<Between> dx = distances ? between(W, f.dw) : std::vector<Between>(), dy = distances ? between(H, f.dh) : std::vector<Between>();
    QImage out(W, H, QImage::Format_ARGB32_Premultiplied);
    qint64 count[kParts] = {};
    for (int y = 0; y < H; ++y) {
        auto *l = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * size_t(W) + size_t(x);
            const int p = part[i];
            ++count[p];
            if (!(shown >> p & 1)) { l[x] = 0; continue; }
            int c[3] = {colour[p][0], colour[p][1], colour[p][2]};
            // what stands still is lighter near and darker far away
            if (p >= kRest && p != kWater && distances) {
                const float t = .35f + .9f * std::clamp((value(f.near, f.dw, dx[size_t(x)], dy[size_t(y)]) - f.low) / (1 - f.low), 0.f, 1.f);
                for (int &v : c) v = std::min(255, int(float(v) * t));
            }
            // the line between two parts is clearer
            const bool edge = (x > 0 && part[i - 1] != p) || (x + 1 < W && part[i + 1] != p) || (y > 0 && part[i - size_t(W)] != p) || (y + 1 < H && part[i + size_t(W)] != p);
            l[x] = qPremultiply(qRgba(c[0], c[1], c[2], edge ? 230 : 105));
        }
    }
    if (share) { share->clear(); for (const qint64 n : count) *share << double(n) / (double(W) * H); }
    if (withGrid) {
        const QImage lines = grid(f, part, shown);
        out = out.scaled(lines.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QPainter(&out).drawImage(0, 0, lines);
    }
    return out;
}

// Every place has a distance, so a place in space (its unit is not known, nor the lens: about that of a
// usual camera). Drawn is where the planes of a lattice of cubes cut the surfaces.
QImage PictureParts::grid(const Found &f, const std::vector<uchar> &part, int shown)
{
    const int W = 1600 * f.w / std::max(f.w, f.h), H = 1600 * f.h / std::max(f.w, f.h);
    if (W < 4 || H < 4) return {};
    const std::vector<Between> xs = between(W, f.dw), ys = between(H, f.dh);
    const size_t n = size_t(W) * size_t(H);
    std::vector<float> flat(n);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) flat[size_t(y) * size_t(W) + size_t(x)] = value(f.near, f.dw, xs[size_t(x)], ys[size_t(y)]);
    flat = blurred(blurred(flat, W, H, 3), W, H, 3);
    const std::vector<float> calm = blurred(blurred(flat, W, H, 14), W, H, 14);       // leaves and stones would only tangle the lines
    std::vector<uchar> of(n);
    std::vector<float> place[3];
    for (auto &p : place) p.resize(n);
    constexpr float kSide = .16f;                       // of a cube; the nearest things are at about 1
    const float lens = .75f * float(W);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const size_t i = size_t(y) * size_t(W) + size_t(x);
            of[i] = part[size_t(y * f.h / H) * size_t(f.w) + size_t(x * f.w / W)];
            const float far = 1 / std::max(1e-3f, of[i] == 1 || of[i] == kWater ? flat[i] : calm[i]) / kSide;
            place[0][i] = (float(x) - float(W) / 2) / lens * far;
            place[1][i] = (float(y) - float(H) / 2) / lens * far;
            place[2][i] = far;
        }
    QImage out(W, H, QImage::Format_ARGB32_Premultiplied);
    out.fill(Qt::transparent);
    for (int y = 1; y + 1 < H; ++y) {
        auto *l = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 1; x + 1 < W; ++x) {
            const size_t i = size_t(y) * size_t(W) + size_t(x);
            const int p = of[i];
            if (p == 0 || !(shown >> p & 1) || flat[i] < .004f) continue;
            float line = 0, dark = 0;
            for (int k = 0; k < 3; ++k) {
                if (k == 1 && (p == 1 || p == kWater)) continue;        // no heights on the ground: they would cross it aslant
                const std::vector<float> &v = place[k];
                const float gx = (v[i + 1] - v[i - 1]) / 2, gy = (v[i + size_t(W)] - v[i - size_t(W)]) / 2;
                const float steep = std::sqrt(gx * gx + gy * gy) + 1e-9f;
                if (steep > .5f) continue;                              // from one thing to another behind it
                // far away the lines would be one on the other: there only every second, fourth... is left
                for (float every = 1; every <= 64; every *= 2) {
                    const float gap = every / steep, room = std::clamp((gap - 20) / 20, 0.f, 1.f);
                    if (room <= 0) continue;
                    const float q = v[i] / every, away = std::abs(q - std::round(q)) * gap;
                    line = std::max(line, std::clamp(2.1f - away, 0.f, 1.f) * room);
                    dark = std::max(dark, std::clamp(4.5f - away, 0.f, 1.f) * room);
                    if (room >= 1) break;
                }
            }
            if (dark <= 0) continue;
            const int white = int(line * 240), alpha = int(line * 240 + (1 - line) * dark * 110);
            l[x] = qRgba(white, white, white, std::max(white, alpha));
        }
    }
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
            background<std::shared_ptr<Found>>([r, picture]() -> std::shared_ptr<Found> {
                const AiTensor *t = r.outputs.isEmpty() ? nullptr : &r.outputs.first();
                auto f = std::make_shared<Found>();
                if (!t || t->type != QLatin1String("f32") || t->shape.size() != 4 || t->data.size() != AiMessage::bytesOf(t->type, t->shape)
                    || !name(reinterpret_cast<const float *>(t->data.constData()), int(t->shape[1]), int(t->shape[3]), int(t->shape[2]), picture, f.get())) return nullptr;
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
