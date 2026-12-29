#include "MaskEdges.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "AiModels.h"
#include "AiWorkerHost.h"
#include "MaskMath.h"
#include "MaskStore.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <future>

using namespace MaskMath;

namespace {
constexpr int kTimeoutMs = 300000;                  // on the processor, loading included
const QString kCaps = QStringLiteral("video/x-raw,format=BGRA,pixel-aspect-ratio=1/1");

struct Problem { QString text; };
struct Stopped {};
}

struct MaskEdges::Work {
    struct Job { QString file, into, before; };

    MaskEdges *me;
    QString model, path;
    QStringList hw;
    QList<Job> jobs;
    QString note;
    QStringList written;
    int all = 0, count = 0;

    // The worker belongs to the main thread; here the answer is waited for.
    QByteArray ask(const QByteArray &tile)
    {
        if (me->m_stop) throw Stopped();
        auto p = std::make_shared<std::promise<AiResult>>();
        std::future<AiResult> f = p->get_future();
        QMetaObject::invokeMethod(me, [c = me, m = model, tile, p] {
            c->m_worker->submit(m, {{QStringLiteral("pixel_values"), QStringLiteral("f32"), {1, 4, kEdgeTile, kEdgeTile}, tile}}, c,
                                [p](const AiResult &r) { p->set_value(r); }, kTimeoutMs);
        }, Qt::QueuedConnection);
        while (f.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) if (me->m_stop) throw Stopped();
        const AiResult r = f.get();
        if (!r.ok) throw Problem{r.error};
        if (!r.note.isEmpty()) note = r.note;
        if (r.outputs.isEmpty() || r.outputs[0].type != QLatin1String("f32") || r.outputs[0].data.size() != qsizetype(kEdgeTile) * kEdgeTile * qsizetype(sizeof(float)))
            throw Problem{QStringLiteral("The model's answer cannot be used.")};
        return r.outputs[0].data;
    }

    MaskStore::Frame refine(const MaskStore::Raw &rough, const QImage &picture)
    {
        const MaskStore::Frame same{rough.cut, rough.w, rough.h, qCompress(rough.v, 1), rough.seen};
        if (!rough.seen || picture.isNull()) return same;
        const EdgeArea a = edgeArea(rough.v, rough.w, rough.h, rough.cut, rough.picture);
        const QList<QPoint> tiles = edgeTiles(a);
        if (tiles.isEmpty()) return same;
        // the picture that was read may have another size than the one the mask was made on
        const double kx = double(picture.width()) / rough.picture.width(), ky = double(picture.height()) / rough.picture.height();
        static const float half[3] = {.5f, .5f, .5f};
        const QByteArray rgb = pixels(picture, {a.cut.x * kx, a.cut.y * ky, a.cut.w * kx, a.cut.h * ky}, a.w, a.h, half, half);
        const auto *from = reinterpret_cast<const float *>(rgb.constData());
        const qsizetype plane = qsizetype(a.w) * a.h;
        std::vector<float> sum(size_t(plane), 0.f), weight(size_t(plane), 0.f);
        for (const QPoint &t : tiles) {
            const int w = std::min(kEdgeTile, a.w - t.x()), h = std::min(kEdgeTile, a.h - t.y());
            QByteArray in(qsizetype(kEdgeTile) * kEdgeTile * 4 * qsizetype(sizeof(float)), 0);
            auto *to = reinterpret_cast<float *>(in.data());
            for (int c = 0; c < 4; ++c)
                for (int y = 0; y < h; ++y) {
                    const float *s = (c < 3 ? from + c * plane : a.known.data()) + qsizetype(t.y() + y) * a.w + t.x();
                    std::memcpy(to + (qsizetype(c) * kEdgeTile + y) * kEdgeTile, s, size_t(w) * sizeof(float));
                }
            const QByteArray out = ask(in);
            const auto *v = reinterpret_cast<const float *>(out.constData());
            const auto ramp = [](int i) { return float(std::min({i, kEdgeTile - 1 - i, 64})) / 64.f + 0.01f; };
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const size_t i = size_t(t.y() + y) * size_t(a.w) + size_t(t.x() + x);
                    const float k = ramp(x) * ramp(y);
                    sum[i] += v[y * kEdgeTile + x] * k;
                    weight[i] += k;
                }
        }
        QByteArray out(plane, Qt::Uninitialized);
        for (size_t i = 0; i < size_t(plane); ++i) {
            const float v = a.known[i] == 0.5f && weight[i] > 0 ? sum[i] / weight[i] : a.known[i];
            out[qsizetype(i)] = char(uchar(std::isfinite(v) ? std::clamp(v, 0.f, 1.f) * 255.f + 0.5f : 0.f));
        }
        return {a.cut, a.w, a.h, qCompress(out, 1), true};
    }

    void step() { ++count; me->m_done = double(count) / std::max(1, all); }

    void one(const Job &j)
    {
        qint64 gap = 0;
        const QList<qint64> times = me->m_store->times(j.file, &gap);
        if (times.isEmpty()) return;
        QMap<qint64, MaskStore::Frame> done;
        QSize picture;
        const auto name = [](const QString &f, qint64 us) { return f + QLatin1Char('#') + QString::number(us); };
        for (const qint64 us : me->m_store->times(j.before)) {
            const MaskStore::Raw r = me->m_store->raw(name(j.before, us));
            if (r.v.isEmpty() || !times.contains(us)) continue;
            picture = r.picture;
            done.insert(us, {r.cut, r.w, r.h, qCompress(r.v, 1), r.seen});
        }
        // what there is already is not lost when it ends early
        struct Writer {
            std::function<void()> f;
            ~Writer() { f(); }
        };
        QString why;
        {
            const Writer w{[&] {
                if (done.isEmpty()) return;
                why = MaskStore::write(me->m_store->path(j.into), QFileInfo(path).fileName(), picture, gap, done);
                if (why.isEmpty()) written << j.into;
            }};
            const auto work = [&](qint64 us, const QImage &p) {
                const MaskStore::Raw r = me->m_store->raw(name(j.file, us));
                if (r.v.isEmpty()) throw Problem{QStringLiteral("The mask's file cannot be read.")};
                picture = r.picture;
                done.insert(us, refine(r, p));
                step();
            };
            const auto stopped = [this] { return bool(me->m_stop); };
            if (times.size() == 1) {                // a clicked frame
                if (done.isEmpty()) {
                    MediaFrames::Reader reader(path, hw, stopped);
                    bool clamped = false;
                    const QImage p = reader.at(double(times[0]) / 1e6, &clamped);
                    if (me->m_stop) throw Stopped();
                    if (p.isNull()) throw Problem{QStringLiteral("The picture cannot be read: ") + reader.error()};
                    work(times[0], p);
                }
            } else {
                qsizetype next = 0;
                while (next < times.size() && done.contains(times[next])) ++next;
                if (next < times.size()) {
                    MediaFrames::Sequence frames(path, hw, stopped, kCaps);
                    std::exception_ptr bad;         // (read() has a picture mapped while it calls)
                    frames.read(double(times[next]) / 1e6, double(times.last() + gap / 2) / 1e6, [&](double t, const QImage &p, bool) {
                        try {
                            const qint64 us = std::llround(t * 1e6);
                            auto i = std::lower_bound(times.begin(), times.end(), us);
                            if (i == times.end() || (i != times.begin() && us - *(i - 1) < *i - us)) --i;
                            if (std::abs(*i - us) <= gap / 2 && !done.contains(*i)) work(*i, p);
                            return !me->m_stop;
                        } catch (...) { bad = std::current_exception(); return false; }
                    });
                    if (bad) std::rethrow_exception(bad);
                    if (me->m_stop) throw Stopped();
                    if (!frames.error().isEmpty()) throw Problem{QStringLiteral("The picture cannot be read: ") + frames.error()};
                }
                // a frame that did not come (it cannot be decoded any more) stays as it was
                for (const qint64 us : times) if (!done.contains(us)) work(us, {});
            }
        }
        if (!why.isEmpty()) throw Problem{why};
    }
};

MaskEdges::MaskEdges(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_store(std::move(store)), m_timer(new QTimer(this))
{
    m_timer->setInterval(200);
    connect(m_timer, &QTimer::timeout, this, [this, clock = QElapsedTimer(), start = 0.0]() mutable {
        const double p = std::clamp(m_done.load(), 0.0, 1.0);
        if (p <= 0) clock.invalidate();
        else if (!clock.isValid()) { clock.start(); start = p; }
        const double left = clock.isValid() && clock.elapsed() > 3000 && p > start ? double(clock.elapsed()) / 1000 * (1 - p) / (p - start) : -1;
        if (p == m_progress) return;
        m_progress = p;
        m_left = left;
        emit progressChanged();
    });
}

MaskEdges::~MaskEdges()
{
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
}

int MaskEdges::missing(const QString &file, const QString &into) const
{
    const QList<qint64> want = m_store->times(file), have = m_store->times(into);
    return int(std::count_if(want.begin(), want.end(), [&have](qint64 us) { return !std::binary_search(have.begin(), have.end(), us); }));
}

QString MaskEdges::start(const QString &model, const QString &media, const QVariantList &list)
{
    if (m_running) return QStringLiteral("The edges of a mask are being refined already.");
    if (m_thread.joinable()) m_thread.join();
    if (!m_models->isReady(model)) return QStringLiteral("The model for fine edges is not downloaded (Settings > AI > Models).");
    Work w{this, model, media.startsWith(QLatin1String("file:")) ? QUrl(media).toLocalFile() : media, {}, {}, {}, {}, 0, 0};
    if (!QFileInfo::exists(w.path)) return QStringLiteral("The clip's media file is not there.");
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        w.jobs << Work::Job{m.value(QStringLiteral("file")).toString(), m.value(QStringLiteral("into")).toString(), m.value(QStringLiteral("before")).toString()};
        w.all += missing(w.jobs.last().file, w.jobs.last().before);
    }
    if (w.jobs.isEmpty()) return QStringLiteral("There is no mask to refine.");
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) w.hw = m_backend->thumbnailDecodeElements();

    m_stop = false;
    m_done = 0;
    m_progress = 0;
    m_left = -1;
    m_running = true;
    m_timer->start();
    emit progressChanged();
    emit runningChanged();
    m_thread = std::thread([this, w]() mutable {
        QElapsedTimer clock;
        clock.start();
        QString error;
        bool stopped = false;
        // what the hardware decoder refuses the processor may still read
        for (int turn = 0; turn < 2; ++turn) {
            error.clear();
            try { while (!w.jobs.isEmpty()) { w.one(w.jobs.first()); w.jobs.removeFirst(); } }
            catch (const Problem &p) { error = p.text; }
            catch (const Stopped &) { stopped = true; }
            catch (const std::bad_alloc &) { error = QStringLiteral("There is not enough memory."); }
            if (error.isEmpty() || w.hw.isEmpty() || w.count > 0) break;
            w.hw.clear();
        }
        qInfo().noquote() << "MaskEdges:" << w.count << "frames," << clock.elapsed() / std::max(1, w.count) << "ms each" << (stopped ? "(stopped)" : "") << error;
        const QVariantMap r{{QStringLiteral("files"), w.written}, {QStringLiteral("frames"), w.count}, {QStringLiteral("stopped"), stopped},
                            {QStringLiteral("note"), w.note}, {QStringLiteral("error"), error}};
        QMetaObject::invokeMethod(this, [this, r] { end(r); }, Qt::QueuedConnection);
    });
    return {};
}

void MaskEdges::stop() { m_stop = true; }

void MaskEdges::end(const QVariantMap &r)
{
    if (m_thread.joinable()) m_thread.join();
    m_timer->stop();
    m_running = false;
    m_progress = 0;
    m_left = -1;
    emit progressChanged();
    emit runningChanged();
    emit finished(r);
}
