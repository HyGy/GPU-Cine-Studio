#include "ObjectMask.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "../ObjectFile.h"
#include "AiModels.h"
#include "AiWorkerHost.h"
#include "MaskMath.h"
#include "MaskStore.h"
#include "SamFamily.h"

#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QQuickImageProvider>
#include <QTimer>
#include <QColor>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <map>
#include <thread>

using namespace MaskMath;
using namespace SamFamily;

namespace {

template <typename T> QByteArray bytesOf(const std::vector<T> &v)
{
    return QByteArray(reinterpret_cast<const char *>(v.data()), qsizetype(v.size() * sizeof(T)));
}

} // namespace

// One picture as a model sees it.
struct ObjectMask::Shot {
    QString path, network;
    double time = 0;
    QImage picture;
    QList<AiTensor> whole, part;                    // the encoder's answers
    Cut cut;                                        // what `part` shows
};

struct ObjectMask::Job {
    QString key, model, network, path, note, base;  // base: the mask it goes on from
    QString file;
    double time = 0, gap = 0.04;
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
    using Get = std::function<QImage(const QString &, double, double, bool, QRgb)>;
    explicit Provider(Get get) : QQuickImageProvider(QQuickImageProvider::Image), m_get(std::move(get)) {}
    QImage requestImage(const QString &id, QSize *size, const QSize &) override
    {
        const QStringList p = id.split(QLatin1Char('/'));
        // (the name may come with its own slashes decoded)
        const qsizetype n = p.size();
        QImage img = n >= 4 ? m_get(QUrl::fromPercentEncoding(p.mid(0, n - 3).join(QLatin1Char('/')).toUtf8()), p[n - 3].toDouble(), p[n - 2].toDouble(), p[n - 1].startsWith(QLatin1Char('1')), tint(p[n - 1])) : QImage();
        if (img.isNull()) { img = QImage(1, 1, QImage::Format_ARGB32_Premultiplied); img.fill(Qt::transparent); }
        if (size) *size = img.size();
        return img;
    }
private:
    static QRgb tint(const QString &last)           // "1-ff8800"
    {
        const QColor c(QLatin1Char('#') + last.section(QLatin1Char('-'), 1));
        return c.isValid() ? c.rgb() : qRgb(40, 200, 255);
    }
    Get m_get;
};
}

ObjectMask::ObjectMask(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_store(std::move(store)), m_forget(new QTimer(this))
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
    return new Provider([s = m_store](const QString &name, double grow, double soft, bool invert, QRgb tint) { return s->overlay(name, grow, soft, invert, tint); });
}

QString ObjectMask::working() const { return m_job && !m_job->cancelled ? m_job->key : QString(); }

void ObjectMask::drop(int id) { m_store->drop(id); }

// ---- the files of the project ----------------------------------------------

QVariantMap ObjectMask::openProject(const QString &dir, const QString &inProject)
{
    m_store->setDir(dir);
    m_seen.clear();
    m_saved.clear();
    QString problem;
    const QJsonArray l = ObjectFile::read(dir, QJsonDocument::fromJson(inProject.toUtf8()).array(), true, &problem);
    QFile f(ObjectFile::path(dir));
    if (f.open(QIODevice::ReadOnly)) {              // (what was just added to it is still to be written)
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        m_saved = QJsonDocument(root.value(QLatin1String("objects")).toArray()).toJson(QJsonDocument::Compact)
            + QJsonDocument(root.value(QLatin1String("tracking")).toObject()).toJson(QJsonDocument::Compact);
    }
    return {{QStringLiteral("objects"), QString::fromUtf8(QJsonDocument(l).toJson(QJsonDocument::Compact))}, {QStringLiteral("problem"), problem}};
}

QString ObjectMask::saveObjects(const QString &objects, const QString &tracking)
{
    const QFileInfo masks(m_store->folder());
    if (m_store->folder().isEmpty()) return {};
    const QJsonArray l = QJsonDocument::fromJson(objects.toUtf8()).array();
    const QJsonObject t = QJsonDocument::fromJson(tracking.toUtf8()).object();
    const QByteArray now = QJsonDocument(l).toJson(QJsonDocument::Compact) + QJsonDocument(t).toJson(QJsonDocument::Compact);
    if (now == m_saved) { for (const QJsonValue &o : l) m_seen << o.toObject().value(QLatin1String("id")).toString(); return {}; }
    const QString why = ObjectFile::write(masks.path(), l, t, &m_seen);
    if (why.isEmpty()) m_saved = now;
    return why;
}

bool ObjectMask::copyTo(const QString &dir) { return m_store->copyTo(dir); }
QString ObjectMask::newFile(const QString &media) const { return m_store->newFile(media); }
bool ObjectMask::has(const QString &file) const { return m_store->has(file); }
QString ObjectMask::maskAt(const QStringList &files, double t) const { return m_store->nameAt(files, t); }

QVariantMap ObjectMask::extent(const QString &name) const
{
    const QImage g = name.isEmpty() ? QImage() : m_store->gray(name);
    if (g.isNull()) return {};
    int x0 = g.width(), x1 = -1, y0 = g.height(), y1 = -1, n = 0;
    for (int y = 0; y < g.height(); ++y) {
        const uchar *l = g.constScanLine(y);
        for (int x = 0; x < g.width(); ++x)
            if (l[x] > 127) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = y; ++n; }
    }
    const auto part = [](int v, int all) { return std::round(1000.0 * v / all) / 1000; };
    if (!n) return {{QStringLiteral("share"), 0.0}};
    return {{QStringLiteral("x"), part(x0, g.width())}, {QStringLiteral("y"), part(y0, g.height())}, {QStringLiteral("w"), part(x1 + 1 - x0, g.width())},
            {QStringLiteral("h"), part(y1 + 1 - y0, g.height())}, {QStringLiteral("share"), std::round(1e4 * n / (double(g.width()) * g.height())) / 1e4}};
}

QVariantList ObjectMask::motion(const QStringList &files, double from, double to) const
{
    // the frames, each from the last file that has it (two trackings count the same frame a little apart)
    std::map<qint64, QString> frames;
    for (const QString &f : files) {
        qint64 gap = 0;
        for (const qint64 us : m_store->times(f, &gap)) {
            if (double(us) / 1e6 < from - 1e-4 || double(us) / 1e6 > to + 1e-4) continue;
            for (auto i = frames.lower_bound(us - gap / 2); i != frames.end() && i->first <= us + gap / 2;) i = frames.erase(i);
            frames[us] = f + QLatin1Char('#') + QString::number(us);
        }
    }
    struct Seen { qint64 us; QString name; double x = 0, y = 0, size = 0; };
    std::vector<Seen> all;
    for (const auto &[us, name] : frames) all.push_back({us, name});
    const auto work = [this, &all](size_t first, size_t step) {
        for (size_t k = first; k < all.size(); k += step) {
            const MaskStore::Raw r = m_store->raw(all[k].name);
            if (r.v.isEmpty() || r.picture.isEmpty()) continue;
            double n = 0, sx = 0, sy = 0;
            for (int y = 0; y < r.h; ++y) {
                const uchar *l = reinterpret_cast<const uchar *>(r.v.constData()) + qsizetype(y) * r.w;
                int c = 0;
                qint64 at = 0;
                for (int x = 0; x < r.w; ++x) if (l[x] > 127) { ++c; at += x; }
                n += c;
                sx += double(at);
                sy += double(c) * y;
            }
            if (n < 4) continue;
            all[k].x = (r.cut.x + (sx / n + 0.5) / r.w * r.cut.w) / r.picture.width();
            all[k].y = (r.cut.y + (sy / n + 0.5) / r.h * r.cut.h) / r.picture.height();
            all[k].size = std::sqrt(n / (double(r.w) * r.h) * r.cut.w * r.cut.h / (double(r.picture.width()) * r.picture.height()));
        }
    };
    const size_t threads = std::clamp<size_t>(std::thread::hardware_concurrency() / 2, 1, 8);
    std::vector<std::future<void>> parts;
    for (size_t i = 0; i < threads; ++i) parts.push_back(std::async(std::launch::async, work, i, threads));
    for (auto &p : parts) p.get();
    QVariantList out;
    for (const Seen &s : all)
        if (s.size > 0) out << QVariantMap{{QStringLiteral("t"), double(s.us) / 1e6}, {QStringLiteral("x"), s.x}, {QStringLiteral("y"), s.y}, {QStringLiteral("size"), s.size}};
    return out;
}

QVariantList ObjectMask::ranges(const QStringList &files) const
{
    QVariantList out;
    for (const QPointF &r : m_store->ranges(files)) out << QVariantMap{{QStringLiteral("from"), r.x()}, {QStringLiteral("to"), r.y()}};
    return out;
}

// The other projects of the same folder (and this one as it is on the disk) need theirs too.
static QString withProjectFiles(QString used, const QString &masks)
{
    const QDir d(QFileInfo(masks).absolutePath());
    for (const QString &n : d.entryList({QStringLiteral("*.gpucs"), QStringLiteral("*.gpucs.autosave")}, QDir::Files | QDir::Hidden)) {
        QFile f(d.filePath(n));
        if (f.open(QIODevice::ReadOnly)) used += QString::fromUtf8(f.readAll());
    }
    QFile f(ObjectFile::path(d.path()));
    if (f.open(QIODevice::ReadOnly)) used += QString::fromUtf8(f.readAll());
    return used;
}

QVariantList ObjectMask::lost(const QString &media, const QString &text) const
{
    if (m_store->folder().isEmpty()) return {};
    const QString used = withProjectFiles(text, m_store->folder()), name = QFileInfo(media).fileName();
    struct Found { QDateTime when; QVariantMap row; };
    std::vector<Found> found;
    for (const QVariant &v : m_store->files()) {
        const QString file = v.toMap().value(QStringLiteral("file")).toString();
        if (v.toMap().value(QStringLiteral("name")).toString() != name || used.contains(file)) continue;
        const QList<qint64> times = m_store->times(file);
        if (times.size() < 2) continue;             // (a click only)
        const QList<QPointF> parts = m_store->ranges(QStringList{file});
        const QDateTime when = QFileInfo(m_store->path(file)).lastModified();
        found.push_back({when, {{QStringLiteral("file"), file}, {QStringLiteral("from"), parts.first().x()}, {QStringLiteral("to"), parts.last().y()}, {QStringLiteral("frames"), int(times.size())},
                                {QStringLiteral("when"), when.toString(QStringLiteral("yyyy-MM-dd HH:mm"))}, {QStringLiteral("picture"), file + QLatin1Char('#') + QString::number(times[times.size() / 2])}}});
    }
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.when > b.when; });
    QVariantList out;
    for (const Found &f : found) out << f.row;
    return out;
}

QVariantMap ObjectMask::usage(const QString &text) const
{
    const QString used = withProjectFiles(text, m_store->folder());
    struct Kid { double bytes = 0, files = 0; };
    QMap<QString, Kid> kids;                        // by the media they are of
    Kid old, all;
    for (const QVariant &v : m_store->files()) {
        const QVariantMap f = v.toMap();
        const double bytes = f.value(QStringLiteral("bytes")).toDouble();
        const QString name = f.value(QStringLiteral("name")).toString();
        Kid &k = used.contains(f.value(QStringLiteral("file")).toString()) ? kids[name.isEmpty() ? QStringLiteral("(unreadable)") : name] : old;
        for (Kid *to : {&k, &all}) { to->bytes += bytes; to->files += 1; }
    }
    QVariantList l;
    const auto add = [&l](const QString &key, const QString &label, const QString &detail, const Kid &k) {
        l << QVariantMap{{QStringLiteral("key"), key}, {QStringLiteral("label"), label}, {QStringLiteral("detail"), detail}, {QStringLiteral("bytes"), k.bytes}, {QStringLiteral("files"), k.files}};
    };
    for (auto i = kids.begin(); i != kids.end(); ++i) add(QStringLiteral("of:") + i.key(), i.key(), {}, i.value());
    if (old.files > 0) add(QStringLiteral("unused"), QStringLiteral("Not used any more"), QStringLiteral("only undo, or Bring Back on the Objects tab of Logging, may still need them"), old);
    if (const QFileInfo f(ObjectFile::path(QFileInfo(m_store->folder()).path())); f.isFile()) {
        const Kid k{double(f.size()), 1};
        add(QStringLiteral("objects"), QStringLiteral("The objects themselves"), QStringLiteral("objects.json: names, colours, clicks"), k);
        QVariantMap row = l.last().toMap();
        row[QStringLiteral("deletable")] = false;
        l.last() = row;
        all.bytes += k.bytes;
        all.files += 1;
    }
    return {{QStringLiteral("kind"), QStringLiteral("masks")}, {QStringLiteral("label"), QStringLiteral("Object masks")}, {QStringLiteral("path"), m_store->folder()},
            {QStringLiteral("bytes"), all.bytes}, {QStringLiteral("files"), all.files}, {QStringLiteral("deletable"), true}, {QStringLiteral("busy"), false}, {QStringLiteral("children"), l}};
}

bool ObjectMask::forget(const QString &key, const QString &text)
{
    const QString used = withProjectFiles(text, m_store->folder());
    bool ok = true;
    for (const QVariant &v : m_store->files()) {
        const QVariantMap f = v.toMap();
        const QString file = f.value(QStringLiteral("file")).toString(), name = f.value(QStringLiteral("name")).toString();
        const bool in = used.contains(file);
        if (key.isEmpty() || (key == QLatin1String("unused") ? !in : in && key == QStringLiteral("of:") + (name.isEmpty() ? QStringLiteral("(unreadable)") : name)))
            ok = QFile::remove(m_store->path(file)) && ok;
    }
    return ok;
}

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

void ObjectMask::find(const QString &key, const QString &model, const QString &path, double time, const QVariantList &clicks, const QString &base,
                      const QString &file, double gap)
{
    // (as cancel(), but `asked` goes on without a gap)
    m_queue.removeIf([&key](const JobPtr &j) { return j->key == key; });
    if (m_job && m_job->key == key) m_job->cancelled = true;
    auto j = std::make_shared<Job>();
    j->key = key;
    j->model = model;
    j->path = path.startsWith(QLatin1String("file:")) ? QUrl(path).toLocalFile() : path;
    j->time = time;
    j->family = SamFamily::of(model);
    j->base = base;
    j->file = file;
    j->gap = gap;
    for (const QVariant &v : clicks) {
        const QVariantMap c = v.toMap();
        j->clicks << Click{c.value(QStringLiteral("x")).toDouble(), c.value(QStringLiteral("y")).toDouble(), c.value(QStringLiteral("add"), true).toBool()};
    }
    // without one click on the object there is nothing to take away from (or a mask to go on from)
    const auto first = std::find_if(j->clicks.begin(), j->clicks.end(), [](const Click &c) { return c.add; });
    if (!base.isEmpty()) {}
    else if (first == j->clicks.end()) j->clicks.clear();
    else std::rotate(j->clicks.begin(), first, first + 1);
    m_queue << j;
    emit workingChanged();
    QMetaObject::invokeMethod(this, [this] { pump(); }, Qt::QueuedConnection);
}

void ObjectMask::prepare(const QString &model)
{
    const Family *f = SamFamily::of(model);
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
    if (m_last && m_last->key == j->key && m_last->network == j->network && m_last->path == j->path && m_last->time == j->time && m_last->base == j->base
        && m_last->clicks.size() < j->clicks.size()
        && std::equal(m_last->clicks.begin(), m_last->clicks.end(), j->clicks.begin(),
                      [](const Click &a, const Click &b) { return a.x == b.x && a.y == b.y && a.add == b.add; })) {
        j->done = int(m_last->clicks.size());
        j->mask = m_last->mask;
        j->away = m_last->away;
    } else if (!j->base.isEmpty()) {
        const QImage g = m_store->gray(j->base);
        if (g.isNull()) { end(j, QStringLiteral("The mask of this frame is not there any more: click the object again.")); return; }
        j->mask = fromGray(g);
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
        emit result({{QStringLiteral("key"), j->key}, {QStringLiteral("file"), j->file}, {QStringLiteral("error"), error}});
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
    if (!j->base.isEmpty() && !j->clicks[j->done].add) {        // only what is there is taken away
        const Cut c = around(j->mask, m_shot->picture.size(), m_shot->cut);
        if (c.isNull()) { take(j); return; }
        if (c.x != m_shot->cut.x || c.y != m_shot->cut.y || c.w != m_shot->cut.w) { m_shot->cut = c; m_shot->part.clear(); }
        encode(j, true, [this, j] { takeAway(j, j->mask); });
        return;
    }
    encode(j, false, [this, j] {
        decode(j, false, j->asked(), {}, [this, j](const AiResult &r) {
            if (!r.ok) { end(j, r.error); return; }
            j->tick("mask", r.ms);
            struct Found { Mask mask; Cut cut; QList<QPointF> frame; };
            background<Found>([r, size = m_shot->picture.size(), clicks = j->now(), old = m_shot->cut, before = j->mask] {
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
                if (j->done == 0 && j->base.isEmpty() && (j->clicks.size() == 1 || !m_last || m_last->key != j->key)) { j->mask = f.mask; publish(j, false); }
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
        const bool first = j->done == 0 && j->base.isEmpty();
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
        if (!j->base.isEmpty()) join(&m, j->mask);          // a click on a mask that is there only adds
        if (c.add || j->done == 0 || m_shot->part.isEmpty() || heedsClick(m, j->mask, c)) { j->mask = std::move(m); take(j); return; }
        takeAway(j, m);
    });
}

// What is there, at the place of the - click alone? That part goes; without one the mask is `m`.
void ObjectMask::takeAway(const JobPtr &j, const Mask &m)
{
    const Click c = j->clicks[j->done];
    decode(j, true, {{c.x, c.y, true}}, {}, [this, j, m](const AiResult &r) {
        if (!r.ok) { end(j, r.error); return; }
        j->tick("part away", r.ms);
        background<Mask>([j, m, r, cut = m_shot->cut, size = m_shot->picture.size()] {
            QList<float> certain;
            if (r.outputs.size() > 1 && r.outputs[1].data.size() == 3 * qsizetype(sizeof(float)))
                for (int i = 0; i < 3; ++i) certain << reinterpret_cast<const float *>(r.outputs[1].data.constData())[i];
            const QList<Mask> parts = placed(r, cut, size);
            const int i = partToCut(parts, certain, j->mask, j->now());
            if (i < 0) {
                if (!j->base.isEmpty()) j->note = QStringLiteral("found nothing separate there to take away.");
                return m;
            }
            Mask rest = j->mask;
            cutAway(&rest, parts[i]);
            j->away << Job::Part{j->done, parts[i]};
            return rest;
        }, [this, j](Mask rest) {
            j->mask = std::move(rest);
            if (!stale(j)) take(j);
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
    QVariantMap r;
    if (last) {
        const QSize picture = m_shot->picture.size();
        const QString why = MaskStore::write(m_store->path(j->file), QFileInfo(j->path).fileName(), picture, std::llround(j->gap * 1e6),
                                             {{std::llround(j->time * 1e6), MaskStore::whole(gray(j->mask), picture)}});
        if (!why.isEmpty()) { end(j, why); return; }
        r.insert(QStringLiteral("file"), j->file);
    } else {
        r.insert(QStringLiteral("id"), m_store->add(gray(j->mask)));
    }
    r.insert({{QStringLiteral("key"), j->key}, {QStringLiteral("last"), last},
                 {QStringLiteral("note"), j->note}, {QStringLiteral("ms"), j->clock.elapsed()}});
    emit result(r);
}
