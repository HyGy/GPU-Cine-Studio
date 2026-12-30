#include "MaskTracker.h"

#include "../BackendManager.h"
#include "../MediaFrames.h"
#include "AiModels.h"
#include "MaskMath.h"
#include "MaskStore.h"
#include "SamFamily.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <future>

using namespace MaskMath;

namespace {
constexpr double kGiveUp = 3;                       // s of the clip without seeing the object
constexpr int kFreshStarts = 5;                     // for one picture: an AI process that has to start again
constexpr double kPartBytes = 400e6;                // pictures held at once on the way back
// A larger picture is made smaller: 4K is enough for the square around the object.
const QString kCaps = QStringLiteral("video/x-raw,format=BGRA,width=[16,3840],height=[16,3840],pixel-aspect-ratio=1/1");

struct Problem { QString text; };
struct Stopped {};
}

struct MaskTracker::Job {
    QString model, path, direction;
    QStringList hw;
    double from = 0, to = 0, at = 0;
    double backAt = 0;                              // where the way back starts: at, or the start of what is there already
    QImage backSeed;
    const SamFamily::Family *family = nullptr;
    QString memory, times;                          // files of the model
    QImage seed;
    struct Mark { double t; QImage mask; };
    QList<Mark> marks;
    QString file;                                   // where the masks go
};

// The work, on the tracker's thread.
struct MaskTracker::Follower {
    MaskTracker *me;
    Job j;
    QString note;
    int track = 0, count = 0;
    QVariantList lost;
    double gap = 0.04;                              // s between two pictures

    Cut cut;                                        // where to look on the next picture
    struct { QByteArray rgb, mask; } last;          // where it was seen last
    qint64 before = -1;
    double unseen = -1;                             // since when, -1 = it is seen
    double previous = -1;
    QElapsedTimer saving;                           // since the file was written last
    qint64 cost = 0;                                // ms that took
    bool saved = false;                             // it is there

    // The worker belongs to the main thread; here the answer is waited for.
    AiResult ask(const QJsonObject &header, const QList<AiTensor> &pictures)
    {
        if (me->m_stop) throw Stopped();
        auto p = std::make_shared<std::promise<AiResult>>();
        std::future<AiResult> f = p->get_future();
        QMetaObject::invokeMethod(me, [w = me->m_worker, c = me, model = j.model, nets = SamFamily::all(j.family), header, pictures, p] {
            w->track(model, nets, header, pictures, c, [p](const AiResult &r) { p->set_value(r); }, SamFamily::kTimeoutMs);
        }, Qt::QueuedConnection);
        while (f.wait_for(std::chrono::milliseconds(20)) != std::future_status::ready) if (me->m_stop) throw Stopped();
        const AiResult r = f.get();
        if (!r.ok && !r.forgotten) throw Problem{r.error};
        if (!r.note.isEmpty()) note = r.note;
        return r;
    }
    AiTensor picture(const QByteArray &rgb) const { const qint64 n = j.family->size; return {QStringLiteral("picture"), QStringLiteral("u8"), {n, n, 3}, rgb}; }
    void tell()                                     // from this mask on
    {
        const qint64 n = j.family->size;
        const auto three = [](const float *v) { return QJsonArray{double(v[0]), double(v[1]), double(v[2])}; };
        ask({{QStringLiteral("start"), true}, {QStringLiteral("size"), n}, {QStringLiteral("mean"), three(j.family->mean)}, {QStringLiteral("dev"), three(j.family->dev)},
             {QStringLiteral("memory"), j.memory}, {QStringLiteral("times"), j.times}},
            {picture(last.rgb), {QStringLiteral("mask"), QStringLiteral("u8"), {n, n}, last.mask}});
    }
    void put(double t, const Cut &c, const QByteArray &mask, bool seen)
    {
        const qint64 us = std::llround(t * 1e6);
        me->m_store->put(track, us, {c, j.family->size, j.family->size, qCompress(mask, 1), seen}, before);
        before = us;
        previous = t;
        ++count;
        // What is done must outlast a crash. (A long track takes long to write: then less often.)
        if (count > 1 && saving.elapsed() > std::max<qint64>(me->m_every, 20 * cost)) {
            QElapsedTimer c;
            c.start();
            saved = me->m_store->save(track, j.file, QFileInfo(j.path).fileName()).isEmpty() || saved;
            cost = c.elapsed();
            saving.start();
        }
    }

    void begin(double t, const QImage &p, const QImage &mask)
    {
        const int n = j.family->size;
        const Cut c = around(fromGray(mask), p.size(), {});
        if (c.isNull()) throw Problem{QStringLiteral("The mask is empty: there is nothing to follow.")};
        last = {rgb(p, c, n), cutOut(mask, c, p.size(), n)};
        tell();
        put(t, c, last.mask, true);
        cut = follow(last.mask, n, c, p.size());
        if (cut.isNull()) cut = c;
        unseen = -1;
    }
    bool next(double t, const QImage &p)            // false: lost
    {
        if (previous >= 0 && std::abs(t - previous) > 1e-4) gap = std::min(0.2, std::abs(t - previous));
        for (const Job::Mark &m : std::as_const(j.marks))
            if (m.t >= t - gap / 4 && m.t < t + gap * 3 / 4) { begin(t, p, m.mask); return true; }
        const int n = j.family->size;
        const QByteArray now = rgb(p, cut, n);
        AiResult r = ask({{QStringLiteral("size"), n}}, {picture(now)});
        // The process was started again, mostly because the video memory was full: that may pass.
        for (int i = 0; r.forgotten && i < kFreshStarts; ++i) {
            for (int k = 0; k < i * 100 && !me->m_stop; ++k) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            tell();
            r = ask({{QStringLiteral("size"), n}}, {picture(now)});
        }
        if (r.forgotten) throw Problem{QStringLiteral("Most likely the video memory is full: the AI model had to start again too often. What is done stays. Close other programs that use the graphics card, then go on.")};
        if (!r.ok || r.outputs.isEmpty() || r.outputs[0].data.size() != qsizetype(n) * n) throw Problem{QStringLiteral("The model's answer cannot be used.")};
        const QByteArray mask = r.outputs[0].data;
        const Cut then = r.score > 0 ? follow(mask, n, cut, p.size()) : Cut();
        put(t, cut, mask, !then.isNull());
        if (!then.isNull()) { last = {now, mask}; cut = then; unseen = -1; return true; }
        if (unseen < 0) unseen = t;
        cut = wider(cut, p.size());
        if (std::abs(t - unseen) < kGiveUp) return true;
        lost << unseen;
        return false;
    }

    void run()
    {
        const auto stopped = [this] { return bool(me->m_stop); };
        MediaFrames::Sequence frames(j.path, j.hw, stopped, kCaps);
        const bool fwd = j.direction != QLatin1String("reverse"), back = j.direction != QLatin1String("forward");
        const double length = std::max(0.001, (fwd ? j.to - j.at : 0) + (back ? j.backAt - j.from : 0));
        const bool apart = back && fwd && j.backAt < j.at - 1e-4;       // what lies between is there already
        QImage first;
        double firstAt = j.backAt;
        // (read() has a picture of GStreamer mapped while it calls: an error waits until it is back)
        bool ended = false;
        std::exception_ptr bad;
        const auto guard = [&bad](const std::function<bool()> &work) {
            try { return work(); } catch (...) { bad = std::current_exception(); return false; }
        };
        const auto check = [&] {
            if (bad) std::rethrow_exception(bad);
            if (me->m_stop) throw Stopped();
            if (!frames.error().isEmpty()) throw Problem{QStringLiteral("The picture cannot be read: ") + frames.error()};
        };
        frames.read(j.at, fwd ? j.to : std::min(j.to, j.at + 0.5), [&](double t, const QImage &p, bool) {
            return guard([&] {
                if (track == 0) {
                    if (back && !apart) { first = p.copy(); firstAt = t; }
                    track = me->m_store->beginTrack(p.size());
                    me->m_making = track;
                    begin(t, p, j.seed);
                    return fwd;
                }
                ended = !next(t, p);
                me->m_done = (t - j.at) / length;
                return !ended;
            });
        });
        check();
        if (track == 0) throw Problem{QStringLiteral("There is no picture at this time.")};
        if (!back) return;

        // The way back: a part at a time, then from its end to its start.
        const double done = fwd ? j.to - j.at : 0;
        if (apart) {
            frames.read(j.backAt, std::min(j.to, j.backAt + 0.5), [&](double t, const QImage &p, bool) { first = p.copy(); firstAt = t; return false; });
            check();
            if (first.isNull()) throw Problem{QStringLiteral("There is no picture at this time.")};
        }
        if (apart || count > 1) { before = -1; previous = -1; if (!apart) --count; begin(firstAt, first, apart ? j.backSeed : j.seed); }
        const double most = std::clamp(kPartBytes / double(first.sizeInBytes()), 4.0, 60.0);
        double each = 1.0 / 60;
        bool on = true;
        for (double hi = firstAt; on && hi > j.from + 1e-4;) {
            const double lo = std::max(j.from, hi - most * each);
            struct Held { double t; QImage p; bool cut; };
            std::vector<Held> part;
            frames.read(lo, hi, [&](double t, const QImage &p, bool c) { if (t < hi - 1e-3) part.push_back({t, p.copy(), c}); return true; });
            check();
            if (part.size() > 1) each = std::max(1.0 / 240, (part.back().t - part.front().t) / double(part.size() - 1));
            // the picture at the border comes whole with the next part
            const bool border = lo > j.from && part.size() > 1 && part.front().cut;
            if (border) part.erase(part.begin());
            const double then = part.empty() ? lo : part.front().t;
            while (on && !part.empty()) {
                on = next(part.back().t, part.back().p);
                me->m_done = (done + j.backAt - part.back().t) / length;
                part.pop_back();
            }
            if (!border && part.empty() && lo > j.from && then >= hi - 1e-6) each *= 2;     // (nothing in it: fewer pictures a second)
            hi = border ? then : lo;
        }
    }
};

MaskTracker::MaskTracker(AiModels *models, AiWorkerHost *worker, std::shared_ptr<MaskStore> store, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_store(std::move(store)), m_timer(new QTimer(this))
{
    m_timer->setInterval(200);
    // the time left: from how it went since the first picture was done
    connect(m_timer, &QTimer::timeout, this, [this, clock = QElapsedTimer(), start = 0.0]() mutable {
        const double p = std::clamp(m_done.load(), 0.0, 1.0);
        if (p <= 0) clock.invalidate();
        else if (!clock.isValid()) { clock.start(); start = p; }
        const double left = clock.isValid() && clock.elapsed() > 3000 && p > start ? double(clock.elapsed()) / 1000 * (1 - p) / (p - start) : -1;
        if (p == m_progress && m_track == m_making) return;
        m_progress = p;
        m_left = left;
        m_track = m_making;
        emit progressChanged();
    });
}

MaskTracker::~MaskTracker()
{
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
}

QString MaskTracker::start(const QVariantMap &o)
{
    if (m_running) return QStringLiteral("An object is being tracked already.");
    if (m_thread.joinable()) m_thread.join();
    Job j;
    j.model = o.value(QStringLiteral("model")).toString();
    j.family = SamFamily::of(j.model);
    if (!j.family || !m_models->isReady(j.model)) return QStringLiteral("The model is not downloaded (Settings > AI > Models).");
    j.path = o.value(QStringLiteral("path")).toString();
    if (j.path.startsWith(QLatin1String("file:"))) j.path = QUrl(j.path).toLocalFile();
    if (!QFileInfo::exists(j.path)) return QStringLiteral("The clip's media file is not there.");
    j.direction = o.value(QStringLiteral("direction")).toString();
    j.from = o.value(QStringLiteral("from")).toDouble();
    j.to = o.value(QStringLiteral("to")).toDouble();
    j.at = std::clamp(o.value(QStringLiteral("at")).toDouble(), j.from, std::max(j.from, j.to));
    j.memory = m_models->filePath(j.model, QStringLiteral("memory.bin"));
    j.times = m_models->filePath(j.model, QStringLiteral("pointer_times.bin"));
    j.seed = m_store->gray(o.value(QStringLiteral("mask")).toString());
    if (j.seed.isNull()) return QStringLiteral("There is no mask on this frame: click the object first.");
    j.backAt = j.at;
    if (o.contains(QStringLiteral("backAt"))) {
        j.backAt = std::clamp(o.value(QStringLiteral("backAt")).toDouble(), j.from, j.at);
        j.backSeed = m_store->gray(o.value(QStringLiteral("backMask")).toString());
        if (j.backSeed.isNull()) return QStringLiteral("There is no mask on this frame: click the object first.");
    }
    for (const QVariant &v : o.value(QStringLiteral("marks")).toList()) {
        const QImage m = m_store->gray(v.toMap().value(QStringLiteral("mask")).toString());
        if (!m.isNull()) j.marks << Job::Mark{v.toMap().value(QStringLiteral("t")).toDouble(), m};
    }
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) j.hw = m_backend->thumbnailDecodeElements();

    // (the whole path: another project may be open when it ends)
    m_file = m_store->newFile(j.path);
    j.file = m_store->path(m_file);

    m_stop = false;
    m_done = 0;
    m_making = m_track = 0;
    m_progress = 0;
    m_left = -1;
    m_running = true;
    m_timer->start();
    emit progressChanged();
    emit runningChanged();
    m_thread = std::thread([this, j, name = m_file]() mutable {
        QElapsedTimer clock;
        clock.start();
        QVariantMap r;
        // what the hardware decoder refuses the processor may still read
        for (int turn = 0; turn < 2; ++turn) {
            Follower f{this, j, {}, 0, 0, {}, 0.04, {}, {}, -1, -1, -1};
            f.saving.start();
            QString error;
            bool stopped = false;
            try { f.run(); }
            catch (const Problem &p) { error = p.text; }
            catch (const Stopped &) { stopped = true; }
            catch (const std::bad_alloc &) { error = QStringLiteral("There is not enough memory."); }
            if (f.track == 0 && !error.isEmpty() && !j.hw.isEmpty()) { j.hw.clear(); continue; }
            QString file;
            if (f.track && f.count > 1) {
                file = name;
                const QString why = m_store->save(f.track, j.file, QFileInfo(j.path).fileName());
                if (!why.isEmpty()) { if (!f.saved) file.clear(); error = why; }
            }
            r = {{QStringLiteral("file"), file}, {QStringLiteral("track"), f.track}, {QStringLiteral("frames"), f.count}, {QStringLiteral("stopped"), stopped}, {QStringLiteral("lost"), f.lost},
                 {QStringLiteral("note"), f.note}, {QStringLiteral("error"), error}};
            qInfo().noquote() << "MaskTracker:" << j.model << j.direction << f.count << "frames," << clock.elapsed() / std::max(1, f.count) << "ms each" << (stopped ? "(stopped)" : "") << error;
            break;
        }
        QMetaObject::invokeMethod(this, [this, r] { end(r); }, Qt::QueuedConnection);
    });
    return {};
}

void MaskTracker::stop() { m_stop = true; }

void MaskTracker::end(const QVariantMap &r)
{
    if (m_thread.joinable()) m_thread.join();
    m_timer->stop();
    m_running = false;
    m_progress = 0;
    m_left = -1;
    m_track = m_making = 0;
    m_store->dropTrack(r.value(QStringLiteral("track")).toInt());
    emit progressChanged();
    emit runningChanged();
    emit finished(r);
}

QString MaskTracker::maskAt(int track, double t) const { return m_store->nameAt(track, t); }

QVariantList MaskTracker::ranges(int track) const
{
    QVariantList out;
    for (const QPointF &r : m_store->ranges(track)) out << QVariantMap{{QStringLiteral("from"), r.x()}, {QStringLiteral("to"), r.y()}};
    return out;
}
