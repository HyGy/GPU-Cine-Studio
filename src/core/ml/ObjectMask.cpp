#include "ObjectMask.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "AiModels.h"
#include "AiWorkerHost.h"
#include "MaskMath.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QQuickImageProvider>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cstring>

using namespace MaskMath;

namespace {

// What differs between the models of one kind. A new one: a line here and an entry in models.json.
struct Family { const char *id; int size; float mean[3], dev[3]; QStringList steps = {}; int heads = 0, parts = 0; };
const Family kFamilies[] = {
    {"sam21-", 1024, {.485f, .456f, .406f}, {.229f, .224f, .225f}},
    // (the four layers that look at the whole picture at once)
    {"sam3", 1008, {.5f, .5f, .5f}, {.5f, .5f, .5f},
     {QStringLiteral("/layers.7/attention/Softmax_output_0"), QStringLiteral("/layers.15/attention/Softmax_output_0"),
      QStringLiteral("/layers.23/attention/Softmax_output_0"), QStringLiteral("/layers.31/attention/Softmax_output_0")}, 16, 8},
};
const Family *familyOf(const QString &model)
{
    for (const Family &f : kFamilies) if (model.startsWith(QLatin1String(f.id))) return &f;
    return nullptr;
}
// The network answers with one mask, the one it is most sure of: for one click mostly a
// part (the jacket). Inside it has three, from a part to the whole thing.
const QString kEncoder = QStringLiteral("vision_encoder.onnx");
const QString kThree = QStringLiteral("/Where_output_0");
AiNetwork encoder(const Family *f) { return {kEncoder, {}, f->steps, f->heads, f->parts}; }
AiNetwork decoder() { return {QStringLiteral("mask_decoder.onnx"), {kThree}}; }
constexpr int kTimeoutMs = 300000;                  // a big model on the processor, loading included

template <typename T> QByteArray bytesOf(const std::vector<T> &v)
{
    return QByteArray(reinterpret_cast<const char *>(v.data()), qsizetype(v.size() * sizeof(T)));
}

} // namespace

struct ObjectMask::Shared {
    QMutex mutex;
    QHash<int, QImage> masks;
    int next = 1;
};

// One picture as a model sees it.
struct ObjectMask::Shot {
    QString path, network;
    double time = 0;
    QImage picture;
    QList<AiTensor> whole, part;                    // the encoder's answers
    Cut cut;                                        // what `part` shows
};

struct ObjectMask::Job {
    QString key, model, network, path, note;
    double time = 0;
    const Family *family = nullptr;
    QList<Click> clicks;
    int done = 0;                                   // clicks already in `mask`
    Mask mask, whole;                               // the answer so far; that on the whole picture for this click
    QList<Mask> answers;                            // on the cut, three for every question
    int waiting = 0;
    bool cancelled = false;
    QElapsedTimer clock;
    QStringList times;                              // for the log
    void tick(const char *what, double run = -1)
    {
        times << QStringLiteral("%1 %2%3").arg(QLatin1String(what)).arg(clock.elapsed()).arg(run < 0 ? QString() : QStringLiteral(" (%1)").arg(run, 0, 'f', 0));
    }
    QList<Click> now() const { return clicks.mid(0, done + 1); }
    struct Part { int click; Mask mask; };
    QList<Part> away;                               // parts that a - click cut off as a whole
    QList<Click> asked() const                      // without the clicks that are dealt with so
    {
        QList<Click> l;
        for (int i = 0; i <= done; ++i) if (std::none_of(away.begin(), away.end(), [i](const Part &p) { return p.click == i; })) l << clicks[i];
        return l;
    }
};

namespace {
class Provider : public QQuickImageProvider
{
public:
    explicit Provider(std::function<QImage(int)> get) : QQuickImageProvider(QQuickImageProvider::Image), m_get(std::move(get)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        const QStringList p = id.split(QLatin1Char('/'));
        QImage img = p.size() == 4 ? m_get(p[0].toInt()) : QImage();
        if (!img.isNull()) img = overlay(img, p[1].toDouble(), p[2].toDouble(), p[3] == QLatin1String("1"));
        else { img = QImage(1, 1, QImage::Format_ARGB32_Premultiplied); img.fill(Qt::transparent); }
        if (size) *size = img.size();
        return img;
    }
private:
    std::function<QImage(int)> m_get;
};
}

ObjectMask::ObjectMask(AiModels *models, AiWorkerHost *worker, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_shared(std::make_shared<Shared>()), m_forget(new QTimer(this))
{
    m_pool.setMaxThreadCount(2);
    m_forget->setSingleShot(true);
    m_forget->setInterval(120000);
    connect(m_forget, &QTimer::timeout, this, [this] { m_shot.reset(); });
}

ObjectMask::~ObjectMask()
{
    m_stop = true;
    m_pool.waitForDone();
}

QQuickImageProvider *ObjectMask::createProvider()
{
    return new Provider([s = m_shared](int id) { QMutexLocker l(&s->mutex); return s->masks.value(id); });
}

QString ObjectMask::working() const { return m_job && !m_job->cancelled ? m_job->key : QString(); }

void ObjectMask::drop(int id) { QMutexLocker l(&m_shared->mutex); m_shared->masks.remove(id); }

template <typename T> void ObjectMask::background(std::function<T()> work, std::function<void(T)> then)
{
    m_pool.start([this, work = std::move(work), then = std::move(then)] {
        auto r = std::make_shared<T>(work());
        if (!m_stop) QMetaObject::invokeMethod(this, [r, then] { then(std::move(*r)); }, Qt::QueuedConnection);
    });
}

// ---- jobs ------------------------------------------------------------------

QStringList ObjectMask::asked() const
{
    QStringList l;
    if (!working().isEmpty()) l << working();
    for (const JobPtr &j : m_queue) l << j->key;
    return l;
}

void ObjectMask::find(const QString &key, const QString &model, const QString &path, double time, const QVariantList &clicks)
{
    // (as cancel(), but `asked` goes on without a gap)
    m_queue.removeIf([&key](const JobPtr &j) { return j->key == key; });
    if (m_job && m_job->key == key) m_job->cancelled = true;
    auto j = std::make_shared<Job>();
    j->key = key;
    j->model = model;
    j->path = path.startsWith(QLatin1String("file:")) ? QUrl(path).toLocalFile() : path;
    j->time = time;
    j->family = familyOf(model);
    for (const QVariant &v : clicks) {
        const QVariantMap c = v.toMap();
        j->clicks << Click{c.value(QStringLiteral("x")).toDouble(), c.value(QStringLiteral("y")).toDouble(), c.value(QStringLiteral("add"), true).toBool()};
    }
    // without one click on the object there is nothing to take away from
    const auto first = std::find_if(j->clicks.begin(), j->clicks.end(), [](const Click &c) { return c.add; });
    if (first == j->clicks.end()) j->clicks.clear();
    else std::rotate(j->clicks.begin(), first, first + 1);
    m_queue << j;
    emit workingChanged();
    QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}

void ObjectMask::prepare(const QString &model)
{
    const Family *f = familyOf(model);
    if (f) m_worker->keep(model, {encoder(f), decoder()});
    else m_worker->keep({});
}

void ObjectMask::cancel(const QString &key)
{
    m_queue.removeIf([&key](const JobPtr &j) { return j->key == key; });
    if (m_job && m_job->key == key) m_job->cancelled = true;
    emit workingChanged();
}

// A cancelled job ends at the next step (a run of the model cannot be interrupted).
bool ObjectMask::stale(const JobPtr &j)
{
    if (!j->cancelled) return false;
    m_job.reset();
    m_forget->start();
    pump();
    return true;
}

void ObjectMask::pump()
{
    if (m_job || m_queue.isEmpty()) return;
    const JobPtr j = m_job = m_queue.takeFirst();
    m_forget->stop();
    j->clock.start();
    emit workingChanged();
    if (!j->family) { end(j, QStringLiteral("This program does not know the model %1.").arg(j->model)); return; }
    if (j->clicks.isEmpty()) { end(j, QStringLiteral("Click the object first.")); return; }
    if (!m_models->isReady(j->model)) { end(j, QStringLiteral("The model is not downloaded (Settings > AI > Models).")); return; }

    j->network = m_models->filePath(j->model, kEncoder);       // (a model can have two versions)

    // one more click than last time: only that one is new
    if (m_last && m_last->key == j->key && m_last->network == j->network && m_last->path == j->path && m_last->time == j->time
        && m_last->clicks.size() < j->clicks.size()
        && std::equal(m_last->clicks.begin(), m_last->clicks.end(), j->clicks.begin(),
                      [](const Click &a, const Click &b) { return a.x == b.x && a.y == b.y && a.add == b.add; })) {
        j->done = int(m_last->clicks.size());
        j->mask = m_last->mask;
        j->away = m_last->away;
    }
    if (m_shot && m_shot->path == j->path && m_shot->time == j->time) {
        if (m_shot->network != j->network) { m_shot->network = j->network; m_shot->whole.clear(); m_shot->part.clear(); m_shot->cut = {}; }
        step(j);
        return;
    }
    m_shot.reset();
    if (!QFileInfo::exists(j->path)) { end(j, QStringLiteral("The clip's media file is not there.")); return; }
    QStringList hw;
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) hw = m_backend->thumbnailDecodeElements();
    struct Read { QImage picture; QString error; };
    background<Read>([this, path = j->path, time = j->time, hw] {
        Read r;
        // what the hardware decoder refuses the processor may still read
        for (const QStringList &use : hw.isEmpty() ? QList<QStringList>{hw} : QList<QStringList>{hw, {}}) {
            bool clamped = false;
            MediaFrames::Reader reader(path, use, [this] { return bool(m_stop); });
            r.picture = reader.at(time, &clamped);
            r.error = reader.error();
            if (!r.picture.isNull() || m_stop) break;
        }
        return r;
    }, [this, j](Read r) {
        if (r.picture.isNull()) { end(j, QStringLiteral("The picture cannot be read: ") + r.error); return; }
        m_shot = std::make_shared<Shot>();
        m_shot->path = j->path;
        m_shot->time = j->time;
        m_shot->network = j->network;
        m_shot->picture = r.picture;
        if (!stale(j)) step(j);
    });
}

void ObjectMask::end(const JobPtr &j, const QString &error)
{
    const bool tell = !j->cancelled;
    m_job.reset();
    m_forget->start();
    if (tell && error.isEmpty()) m_last = j;
    if (tell && !error.isEmpty()) {
        qWarning().noquote() << "ObjectMask:" << error;
        emit result({{QStringLiteral("key"), j->key}, {QStringLiteral("error"), error}});
    }
    emit workingChanged();
    QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}

// ---- the model -------------------------------------------------------------

// The picture (or the part of it) as the model sees it, kept in m_shot.
void ObjectMask::encode(const JobPtr &j, bool cut, std::function<void()> then)
{
    if (!(cut ? m_shot->part : m_shot->whole).isEmpty()) { then(); return; }
    const Cut c = cut ? m_shot->cut : Cut{0, 0, double(m_shot->picture.width()), double(m_shot->picture.height())};
    background<QByteArray>([f = j->family, p = m_shot->picture, c] { return pixels(p, c, f->size, f->mean, f->dev); },
                           [this, j, cut, then](QByteArray data) {
        if (stale(j)) return;
        j->tick("pixels");
        const qint64 n = j->family->size;
        m_worker->submit(j->model, {{QStringLiteral("pixel_values"), QStringLiteral("f32"), {1, 3, n, n}, data}}, this,
                         [this, j, cut, then](const AiResult &r) {
            if (!r.ok) { end(j, r.error); return; }
            if (!r.note.isEmpty()) j->note = r.note;
            j->tick(cut ? "part" : "whole", r.ms);
            QList<AiTensor> out = r.outputs;
            // no other picture is remembered: the model wants that said
            QFile f(m_models->filePath(j->model, QStringLiteral("memory.bin")));
            const QByteArray table = f.open(QIODevice::ReadOnly) ? f.read(4864) : QByteArray();
            if (table.size() != 4864 || out.size() != 3 || out[2].shape.size() != 4 || out[2].shape[1] != 256) {
                end(j, QStringLiteral("The model's files do not fit this program: delete the model and download it again (Settings > AI > Models)."));
                return;
            }
            float none[256];
            std::memcpy(none, table.constData() + 448 * sizeof(float), sizeof none);
            float *v = reinterpret_cast<float *>(out[2].data.data());
            const qsizetype each = out[2].data.size() / qsizetype(256 * sizeof(float));
            for (int c = 0; c < 256; ++c) for (qsizetype i = 0; i < each; ++i) v[c * each + i] += none[c];
            (cut ? m_shot->part : m_shot->whole) = out;
            if (!stale(j)) then();
        }, kTimeoutMs, {QStringLiteral("feats0"), QStringLiteral("feats1"), QStringLiteral("feats2")}, encoder(j->family));
    });
}

void ObjectMask::decode(const JobPtr &j, bool cut, const QList<Click> &clicks, const QList<QPointF> &frame, std::function<void(const AiResult &)> then)
{
    const double W = m_shot->picture.width(), H = m_shot->picture.height();
    const Cut c = cut ? m_shot->cut : Cut{0, 0, W, H};
    std::vector<float> at;
    std::vector<qint32> labels;
    const auto put = [&](double x, double y, int label) {
        at.push_back(float((x * W - c.x) / c.w * j->family->size));
        at.push_back(float((y * H - c.y) / c.h * j->family->size));
        labels.push_back(label);
    };
    for (const Click &k : clicks) put(k.x, k.y, k.add ? 1 : 0);
    for (int i = 0; i < frame.size(); ++i) put(frame[i].x(), frame[i].y(), 2 + i);      // 2, 3 = its two corners
    QList<AiTensor> in = cut ? m_shot->part : m_shot->whole;
    in << AiTensor{QStringLiteral("input_points"), QStringLiteral("f32"), {1, 1, qint64(labels.size()), 2}, bytesOf(at)}
       << AiTensor{QStringLiteral("input_labels"), QStringLiteral("i32"), {1, 1, qint64(labels.size())}, bytesOf(labels)};
    m_worker->submit(j->model, in, this, std::move(then), kTimeoutMs, {kThree, QStringLiteral("iou_scores")}, decoder());
}

// -> the three answers in the picture; none when they cannot be used
static QList<Mask> placed(const AiResult &r, const Cut &cut, const QSize &picture)
{
    if (r.outputs.isEmpty() || r.outputs[0].type != QLatin1String("f32")) return {};
    const AiTensor &t = r.outputs[0];
    const qint64 n = t.shape.isEmpty() ? 0 : t.shape.last();
    if (n < 16 || t.data.size() != 3 * n * n * qint64(sizeof(float))) return {};
    QList<Mask> out;
    for (int i = 0; i < 3; ++i) out << place(reinterpret_cast<const float *>(t.data.constData()) + i * n * n, int(n), cut, picture);
    return out;
}

void ObjectMask::step(const JobPtr &j)
{
    j->answers.clear();
    encode(j, false, [this, j] {
        decode(j, false, j->asked(), {}, [this, j](const AiResult &r) {
            if (!r.ok) { end(j, r.error); return; }
            j->tick("mask", r.ms);
            struct Found { Mask mask; Cut cut; QList<QPointF> frame; };
            background<Found>([r, size = m_shot->picture.size(), clicks = j->now(), old = m_shot->cut, before = j->done > 0 ? j->mask : Mask()] {
                Found f;
                double most = -1;
                for (const Mask &m : placed(r, {0, 0, double(size.width()), double(size.height())}, size)) {
                    // the first click: the whole thing; then what fits best
                    const double s = before.v.empty() ? m.area() : score(m, clicks, before);
                    if (s > most) { most = s; f.mask = m; }
                }
                if (f.mask.v.empty()) return f;
                f.cut = around(f.mask, size, old);
                f.frame = corners(f.mask);
                return f;
            }, [this, j](Found f) {
                if (stale(j)) return;
                if (f.mask.v.empty()) { end(j, QStringLiteral("The model's answer cannot be used.")); return; }
                j->whole = f.mask;
                j->tick("placed");
                if (j->done == 0 && (j->clicks.size() == 1 || !m_last || m_last->key != j->key)) { j->mask = f.mask; publish(j, false); }
                if (f.cut.isNull()) { choose(j); return; }
                if (f.cut.x != m_shot->cut.x || f.cut.y != m_shot->cut.y || f.cut.w != m_shot->cut.w) { m_shot->cut = f.cut; m_shot->part.clear(); }
                encode(j, true, [this, j, f] {
                    // asked with the clicks alone, and with a frame around what was found
                    j->waiting = 2;
                    for (const QList<QPointF> &frame : {QList<QPointF>(), f.frame})
                        decode(j, true, j->asked(), frame, [this, j](const AiResult &r) {
                            if (m_job != j) return;             // the other one failed
                            if (!r.ok) { end(j, r.error); return; }
                            j->tick("mask", r.ms);
                            background<QList<Mask>>([r, cut = m_shot->cut, size = m_shot->picture.size()] { return placed(r, cut, size); },
                                                    [this, j](QList<Mask> m) {
                                if (m_job != j) return;
                                j->answers << m;
                                if (--j->waiting == 0 && !stale(j)) choose(j);
                            });
                        });
                });
            });
        });
    });
}

void ObjectMask::choose(const JobPtr &j)
{
    background<Mask>([j] {
        // the first click: the one on the cut that is the thing found on the whole picture
        const bool first = j->done == 0;
        const Mask &before = first ? j->whole : j->mask;
        const Mask *best = nullptr;
        double most = 0;
        for (const Mask &m : std::as_const(j->answers)) {
            const double s = score(m, j->now(), before, first);
            if (!best || s > most) { most = s; best = &m; }
        }
        if (!best) best = &j->whole;                // (nothing there, or no usable answer)
        Mask m = *best;
        for (const Job::Part &p : std::as_const(j->away)) {      // they stay away, unless this click wants one back
            const Click &c = j->clicks[j->done];
            if (!c.add || !p.mask.at(std::clamp(int(c.x * m.w), 0, m.w - 1), std::clamp(int(c.y * m.h), 0, m.h - 1))) cutAway(&m, p.mask);
        }
        return m;
    }, [this, j](Mask m) {
        if (stale(j)) return;
        const Click c = j->clicks[j->done];
        if (c.add || j->done == 0 || m_shot->part.isEmpty() || heedsClick(m, j->mask, c)) { j->mask = std::move(m); take(j); return; }
        // what is there, at that place alone?
        decode(j, true, {{c.x, c.y, true}}, {}, [this, j, m](const AiResult &r) {
            if (!r.ok) { end(j, r.error); return; }
            j->tick("part away", r.ms);
            background<Mask>([j, m, r, cut = m_shot->cut, size = m_shot->picture.size()] {
                QList<float> certain;
                if (r.outputs.size() > 1 && r.outputs[1].data.size() == 3 * qsizetype(sizeof(float)))
                    for (int i = 0; i < 3; ++i) certain << reinterpret_cast<const float *>(r.outputs[1].data.constData())[i];
                const QList<Mask> parts = placed(r, cut, size);
                const int i = partToCut(parts, certain, j->mask, j->now());
                if (i < 0) return m;
                Mask rest = j->mask;
                cutAway(&rest, parts[i]);
                j->away << Job::Part{j->done, parts[i]};
                return rest;
            }, [this, j](Mask rest) {
                j->mask = std::move(rest);
                if (!stale(j)) take(j);
            });
        });
    });
}

// The mask for one more click is there.
void ObjectMask::take(const JobPtr &j)
{
    if (++j->done < j->clicks.size()) { step(j); return; }
    if (j->mask.area() < 20) { end(j, QStringLiteral("Nothing was found there: click somewhere else on the object.")); return; }
    publish(j, true);
    qInfo().noquote() << "ObjectMask:" << j->model << j->clicks.size() << "clicks," << j->clock.elapsed() << "ms:" << j->times.join(QStringLiteral(", "));
    end(j, {});
}

void ObjectMask::publish(const JobPtr &j, bool last)
{
    int id;
    {
        QMutexLocker l(&m_shared->mutex);
        id = m_shared->next++;
        m_shared->masks.insert(id, gray(j->mask));
    }
    emit result({{QStringLiteral("key"), j->key}, {QStringLiteral("id"), id}, {QStringLiteral("last"), last},
                 {QStringLiteral("note"), j->note}, {QStringLiteral("ms"), j->clock.elapsed()}});
}
