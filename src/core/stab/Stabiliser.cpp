#include "Stabiliser.h"

#include "../BackendManager.h"
#include "../CameraList.h"
#include "../CodecCheck.h"
#include "../MediaFrames.h"
#include "../ProxyGenerator.h"
#include "../ml/AiModels.h"
#include "../ml/AiWorkerHost.h"
#include "../ml/MaskMath.h"
#include "StabMath.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPainter>
#include <QPointer>
#include <QSaveFile>
#include <QStorageInfo>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

namespace {
constexpr int kW = 960, kH = 720;                   // what the motion models take
constexpr int kDepthIn = 518, kCell = 8;
constexpr int kPerPair = 500;                       // matches that are kept
constexpr int kRate = 48000;
constexpr int kTimeoutMs = 300000;
constexpr quint32 kMagic = 0x53544d31;              // "STM1"
constexpr float kMean[3] = {.485f, .456f, .406f}, kDev[3] = {.229f, .224f, .225f};

struct Problem { QString text; };
struct Stopped {};

// Sequence::read() must not be left by an exception: it waits until the read is over.
bool readAll(MediaFrames::Sequence &frames, double from, double to, const std::function<bool(double, const QImage &)> &fn)
{
    std::exception_ptr wrong;
    const bool ok = frames.read(from, to, [&](double time, const QImage &view, bool) {
        try { return fn(time, view); } catch (...) { wrong = std::current_exception(); return false; }
    });
    if (wrong) std::rethrow_exception(wrong);
    return ok;
}

QString plain(const QString &p) { return p.startsWith(QLatin1String("file:")) ? QUrl(p).toLocalFile() : p; }

// ---- the movement as a file

QByteArray pack(const Stab::Motion &m, const std::vector<double> &times, double left)
{
    QByteArray data;
    QDataStream s(&data, QIODevice::WriteOnly);
    s.setVersion(QDataStream::Qt_6_0);
    s << kMagic << qint32(m.pictures) << qint32(m.width) << qint32(m.height) << m.readout << m.lens.f() << m.lens.cx() << m.lens.cy();
    for (const double k : m.lens.k()) s << k;
    s << left;
    for (const double t : times) s << t;
    for (const Stab::Quat &q : m.turn) s << q.w << q.x << q.y << q.z;
    for (const Stab::Vec &p : m.place) s << p.x << p.y << p.z;
    s << qint32(m.depth.w) << qint32(m.depth.h) << qint32(m.depth.cell);
    for (const auto &d : m.depth.of) for (const float v : d) s << quint16(std::lround(std::clamp(v, 0.f, 7.9f) * 8192));
    return qCompress(data, 3);
}

bool unpack(const QByteArray &packed, Stab::Motion *m, std::vector<double> *times, double *left)
{
    const QByteArray data = qUncompress(packed);
    QDataStream s(data);
    s.setVersion(QDataStream::Qt_6_0);
    quint32 magic = 0;
    qint32 n = 0, w = 0, h = 0;
    double f = 0, cx = 0, cy = 0;
    std::array<double, 4> k{};
    s >> magic >> n >> w >> h >> m->readout >> f >> cx >> cy;
    for (double &v : k) s >> v;
    s >> *left;
    if (s.status() != QDataStream::Ok || magic != kMagic || n < 2 || n > 2000000 || w < 16 || h < 16 || w > kW || h > kW || !(f > 1)) return false;
    const size_t knots = size_t(n) * Stab::kKnots + Stab::kKnots;
    if (qint64(data.size()) < qint64(n) * 8 + qint64(knots) * 56) return false;
    m->pictures = n;
    m->width = w;
    m->height = h;
    m->lens = Stab::Lens(f, k, cx, cy);
    times->resize(size_t(n));
    for (double &t : *times) s >> t;
    m->turn.resize(knots);
    for (Stab::Quat &q : m->turn) s >> q.w >> q.x >> q.y >> q.z;
    m->place.resize(knots);
    for (Stab::Vec &p : m->place) s >> p.x >> p.y >> p.z;
    qint32 dw = 0, dh = 0, cell = 0;
    s >> dw >> dh >> cell;
    if (dw < 2 || dh < 2 || cell < 1 || dw * cell > 2 * kW || dh * cell > 2 * kW || s.device()->bytesAvailable() != qint64(n) * dw * dh * 2) return false;
    m->depth.w = dw;
    m->depth.h = dh;
    m->depth.cell = cell;
    m->depth.of.assign(size_t(n), std::vector<float>(size_t(dw) * size_t(dh)));
    for (auto &d : m->depth.of) for (float &v : d) { quint16 x; s >> x; v = float(x) / 8192; }
    return s.status() == QDataStream::Ok;
}

// ---- the sound of a part, 48 kHz stereo; empty = there is none

void onPad(GstElement *, GstPad *pad, gpointer convert)     // the first sound, as the timeline takes it
{
    GstPad *sink = gst_element_get_static_pad(GST_ELEMENT(convert), "sink");
    if (!gst_pad_is_linked(sink)) gst_pad_link(pad, sink);
    gst_object_unref(sink);
}

QByteArray sound(const QString &path, double from, double to, const std::function<bool()> &stop)
{
    GstElement *p = gst_pipeline_new("stabsound");
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr), *convert = gst_element_factory_make("audioconvert", nullptr),
               *rate = gst_element_factory_make("audioresample", nullptr), *sink = gst_element_factory_make("appsink", nullptr);
    GstCaps *caps = gst_caps_new_empty_simple("audio/x-raw");       // no video decoder is opened
    g_object_set(src, "uri", QUrl::fromLocalFile(path).toEncoded().constData(), "caps", caps, "expose-all-streams", FALSE, nullptr);
    gst_caps_unref(caps);
    caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, kRate, "channels", G_TYPE_INT, 2, nullptr);
    g_object_set(sink, "caps", caps, "sync", FALSE, "max-buffers", 32, "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(caps);
    gst_bin_add_many(GST_BIN(p), src, convert, rate, sink, nullptr);
    gst_element_link_many(convert, rate, sink, nullptr);
    g_signal_connect(src, "pad-added", G_CALLBACK(onPad), convert);
    GstBus *bus = gst_element_get_bus(p);
    gst_element_set_state(p, GST_STATE_PAUSED);
    bool there = false;
    for (QElapsedTimer t = [] { QElapsedTimer e; e.start(); return e; }(); !stop() && t.elapsed() < 15000;) {
        GstMessage *m = gst_bus_timed_pop_filtered(bus, 50 * GST_MSECOND, GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
        if (m) {
            there = GST_MESSAGE_TYPE(m) == GST_MESSAGE_ASYNC_DONE;
            gst_message_unref(m);
            break;
        }
        // all its streams are known and none is sound
        GstPad *in = gst_element_get_static_pad(convert, "sink");
        GstState state = GST_STATE_NULL;
        const bool linked = gst_pad_is_linked(in);
        gst_object_unref(in);
        if (!linked && gst_element_get_state(src, &state, nullptr, 0) == GST_STATE_CHANGE_SUCCESS && state >= GST_STATE_PAUSED) break;
    }
    QByteArray out;
    const auto ns = [](double s) { return gint64(std::llround(s * GST_SECOND)); };
    if (there && gst_element_seek(p, 1.0, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), GST_SEEK_TYPE_SET, ns(from), GST_SEEK_TYPE_SET, ns(to))) {
        gst_element_set_state(p, GST_STATE_PLAYING);
        out.resize(qsizetype(std::llround((to - from) * kRate)) * 4);
        out.fill(0);
        QElapsedTimer quiet;
        quiet.start();
        while (!stop() && quiet.elapsed() < 15000) {
            GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
            if (!s) {
                if (gst_app_sink_is_eos(GST_APP_SINK(sink))) break;
                GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
                if (m) { gst_message_unref(m); break; }
                continue;
            }
            quiet.restart();
            GstBuffer *b = gst_sample_get_buffer(s);
            GstMapInfo map;
            if (gst_buffer_map(b, &map, GST_MAP_READ)) {
                const guint64 t = gst_segment_to_stream_time(gst_sample_get_segment(s), GST_FORMAT_TIME, GST_BUFFER_PTS(b));
                qint64 at = GST_CLOCK_TIME_IS_VALID(t) ? std::llround((double(t) / GST_SECOND - from) * kRate) * 4 : 0, skip = std::max<qint64>(0, -at);
                at = std::max<qint64>(0, at);
                const qint64 n = std::min(qint64(map.size) - skip, qint64(out.size()) - at);
                if (n > 0) memcpy(out.data() + at, map.data + skip, size_t(n));
                gst_buffer_unmap(b, &map);
            }
            gst_sample_unref(s);
        }
    }
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(p);
    return out;
}

QString timeLeft(double s)
{
    return s < 90 ? QStringLiteral("about %1 s left").arg(std::max(1, int(std::ceil(s / 5)) * 5)) : QStringLiteral("about %1 min left").arg(int(std::ceil(s / 60)));
}
} // namespace

struct Stabiliser::Job {
    QJsonObject v;                                  // the version
    bool fresh = false, full = false;
    QString media, motion, out;                     // whole paths
    QStringList hw;
    QString device;                                 // of the encoder
    QVariantMap lens;                               // CameraList's entry, {} = calculated
    double from = 0, to = 0, fps = 25;
    int width = 0, height = 0;                      // of the recording
    double analysed = 0;                            // what part of the progress the movement takes
    Stab::Motion m;
    std::vector<double> times;
    QJsonObject results;
};

struct Stabiliser::Answer {
    std::mutex mutex;
    std::condition_variable there;
    std::shared_ptr<AiResult> result;
};

Stabiliser::Stabiliser(AiModels *models, AiWorkerHost *worker, CameraList *cameras, QObject *parent)
    : QObject(parent), m_models(models), m_worker(worker), m_cameras(cameras)
{
}

Stabiliser::~Stabiliser()
{
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
}

// ---- the list ---------------------------------------------------------------

void Stabiliser::openProject(const QString &dir)
{
    cancel();
    m_dir = dir.isEmpty() ? QString() : dir + QStringLiteral("/stabilised");
    m_error.clear();
    ++m_revision;
    emit changed();
}

// Read anew each time: another window of the same project writes it too.
QList<QJsonObject> Stabiliser::load() const
{
    QList<QJsonObject> l;
    QFile f(m_dir + QStringLiteral("/versions.json"));
    if (m_dir.isEmpty() || !f.open(QIODevice::ReadOnly)) return l;
    for (const QJsonValue &v : QJsonDocument::fromJson(f.readAll()).object().value(QLatin1String("versions")).toArray())
        if (v.isObject()) l << v.toObject();
    return l;
}

QString Stabiliser::save(const QList<QJsonObject> &l)
{
    QJsonArray a;
    for (const QJsonObject &v : l) a << v;
    QDir().mkpath(m_dir);
    QSaveFile f(m_dir + QStringLiteral("/versions.json"));
    const bool ok = f.open(QIODevice::WriteOnly) && f.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("versions"), a}}).toJson()) > 0 && f.commit();
    ++m_revision;
    emit changed();
    return ok ? QString() : QStringLiteral("The list of versions cannot be written: ") + f.errorString();
}

QVariantList Stabiliser::versions(const QString &media) const
{
    QVariantList l;
    const QString path = plain(media);
    for (const QJsonObject &v : load()) {
        if (v.value(QLatin1String("media")).toString() != path) continue;
        QVariantMap m = v.toVariantMap();
        for (const char *k : {"small", "full"}) {
            const QString f = whole(v.value(QLatin1String(k)).toString());
            m[QLatin1String(k)] = QFileInfo::exists(f) ? f : QString();
        }
        l << m;
    }
    return l;
}

QVariantMap Stabiliser::versionOf(const QString &file) const
{
    const QString path = plain(file);
    if (m_dir.isEmpty() || !path.startsWith(m_dir + QLatin1Char('/'))) return {};
    for (const QJsonObject &v : load())
        for (const char *k : {"small", "full"})
            if (!v.value(QLatin1String(k)).toString().isEmpty() && whole(v.value(QLatin1String(k)).toString()) == path) return v.toVariantMap();
    return {};
}

void Stabiliser::rename(const QString &id, const QString &name)
{
    const QString n = name.simplified().left(80);
    QList<QJsonObject> l = load();
    for (QJsonObject &v : l) if (v.value(QLatin1String("id")).toString() == id && !n.isEmpty()) v[QStringLiteral("name")] = n;
    m_error = save(l);
}

void Stabiliser::remove(const QString &id)
{
    if (id == m_working) cancel();
    QList<QJsonObject> l = load(), stay;
    QJsonObject gone;
    for (const QJsonObject &v : l) if (v.value(QLatin1String("id")).toString() == id) gone = v; else stay << v;
    if (gone.isEmpty()) return;
    m_error = save(stay);
    if (!m_error.isEmpty()) return;
    for (const char *k : {"small", "full", "motion"}) {
        const QString f = gone.value(QLatin1String(k)).toString();
        // only files of ours; the movement may be another version's too
        if (f.isEmpty() || f.contains(QLatin1String("..")) || QDir::isAbsolutePath(f)
            || std::any_of(stay.cbegin(), stay.cend(), [&](const QJsonObject &v) { return v.value(QLatin1String(k)).toString() == f; })) continue;
        QFile::remove(whole(f));
        QDir(m_dir).rmdir(QFileInfo(f).path());     // (when it is empty)
    }
}

void Stabiliser::relink(const QVariantMap &moved)
{
    if (m_dir.isEmpty() || moved.isEmpty()) return;
    QList<QJsonObject> l = load();
    bool any = false;
    for (QJsonObject &v : l)
        for (auto i = moved.cbegin(); i != moved.cend(); ++i)
            if (v.value(QLatin1String("media")).toString() == plain(i.key())) { v[QStringLiteral("media")] = plain(i.value().toString()); any = true; break; }
    if (any) m_error = save(l);
}

// ---- starting ---------------------------------------------------------------

QString Stabiliser::start(const QVariantMap &wish)
{
    const auto str = [&](const char *k) { return wish.value(QLatin1String(k)).toString(); };
    const auto num = [&](const char *k) { return wish.value(QLatin1String(k)).toDouble(); };
    if (m_running) return QStringLiteral("Another version is being made.");
    if (m_dir.isEmpty()) return QStringLiteral("Save the project first: the versions go into its folder.");
    if (!m_models->isReady(str("flow"))) return QStringLiteral("Download a model for the motion first (Models...).");
    if (!m_models->isReady(str("depth"))) return QStringLiteral("Download a distance model first (Models...).");
    const QString media = plain(str("media"));
    const QFileInfo file(media);
    if (!file.isFile()) return QStringLiteral("The media file is not there.");
    if (num("width") < 64 || num("height") < 64 || !(num("fps") > 1)) return QStringLiteral("The size of the picture is not known yet.");
    if ((num("to") - num("from")) * num("fps") < 12) return QStringLiteral("That is too short: at least half a second is needed.");
    auto j = std::make_shared<Job>();
    j->fresh = true;
    j->lens = m_cameras->camera(str("camera"));
    const auto hash = [](const QString &s) { return QString::fromLatin1(QCryptographicHash::hash(s.toUtf8(), QCryptographicHash::Sha1).toHex()); };
    QString folder = file.completeBaseName();
    folder.replace(QLatin1Char('/'), QLatin1Char('_'));
    folder = folder.left(80) + QLatin1Char('-') + hash(media).left(6);
    const QString id = QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString motion = hash(QStringList{media, QString::number(file.size()), QString::number(file.lastModified().toMSecsSinceEpoch()), QString::number(num("from"), 'f', 4),
                                            QString::number(num("to"), 'f', 4), str("flow"), str("depth"), j->lens.isEmpty() ? QString() : str("camera")}.join(QLatin1Char('\n'))).left(12);
    int number = 1;
    for (const QJsonObject &v : load()) if (v.value(QLatin1String("media")).toString() == media) number = std::max(number, v.value(QLatin1String("number")).toInt() + 1);
    const auto name = [&] { return folder + QLatin1Char('/') + file.completeBaseName() + QStringLiteral("-stabilised-%1.mp4").arg(number); };
    while (QFileInfo::exists(whole(name()))) ++number;
    j->v = QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("number"), number}, {QStringLiteral("name"), QStringLiteral("Version %1").arg(number)}, {QStringLiteral("media"), media},
                       {QStringLiteral("from"), num("from")}, {QStringLiteral("to"), num("to")}, {QStringLiteral("fps"), num("fps")}, {QStringLiteral("width"), int(num("width"))}, {QStringLiteral("height"), int(num("height"))},
                       {QStringLiteral("flow"), str("flow")}, {QStringLiteral("depth"), str("depth")}, {QStringLiteral("camera"), j->lens.isEmpty() ? QString() : str("camera")},
                       {QStringLiteral("smoothing"), std::clamp(num("smoothing"), .05, 10.)}, {QStringLiteral("zoom"), std::clamp(num("zoom"), 1., 4.)}, {QStringLiteral("bounce"), std::clamp(num("bounce"), 0., 1.)},
                       {QStringLiteral("aspect"), str("aspect") == QLatin1String("16:9") ? QStringLiteral("16:9") : QString()},
                       {QStringLiteral("motion"), folder + QLatin1Char('/') + motion + QStringLiteral(".motion")}, {QStringLiteral("small"), name()}, {QStringLiteral("full"), QString()},
                       {QStringLiteral("created"), QDateTime::currentDateTime().toString(Qt::ISODate)}};
    launch(j);
    return {};
}

QString Stabiliser::makeFull(const QString &id)
{
    if (m_running) return QStringLiteral("Another version is being made.");
    for (const QJsonObject &v : load()) {
        if (v.value(QLatin1String("id")).toString() != id) continue;
        if (!QFileInfo::exists(v.value(QLatin1String("media")).toString())) return QStringLiteral("The media file is not there.");
        auto j = std::make_shared<Job>();
        j->v = v;
        j->full = true;
        j->lens = m_cameras->camera(v.value(QLatin1String("camera")).toString());
        j->v[QStringLiteral("full")] = v.value(QLatin1String("small")).toString().chopped(4) + QStringLiteral("-full.mp4");
        if (!QFileInfo::exists(whole(v.value(QLatin1String("motion")).toString())) && (!m_models->isReady(v.value(QLatin1String("flow")).toString()) || !m_models->isReady(v.value(QLatin1String("depth")).toString())))
            return QStringLiteral("The calculated movement is gone, and the models that made it are not downloaded.");
        launch(j);
        return {};
    }
    return QStringLiteral("There is no such version.");
}

void Stabiliser::launch(const std::shared_ptr<Job> &j)
{
    const auto str = [&](const char *k) { return j->v.value(QLatin1String(k)).toString(); };
    const auto num = [&](const char *k) { return j->v.value(QLatin1String(k)).toDouble(); };
    j->media = str("media");
    j->motion = whole(str("motion"));
    j->out = whole(str(j->full ? "full" : "small"));
    j->from = num("from");
    j->to = num("to");
    j->fps = num("fps");
    j->width = int(num("width"));
    j->height = int(num("height"));
    j->device = QStringLiteral("cpu");
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) {
        j->hw = m_backend->thumbnailDecodeElements();
        j->device = m_backend->thumbnailDecodeEffective().section(QLatin1Char('-'), 0, 0);
    }
    if (m_thread.joinable()) m_thread.join();
    m_stop = false;
    m_running = true;
    m_working = str("id");
    m_error.clear();
    m_progress = 0;
    m_step = QStringLiteral("Starting...");
    m_told = 0;
    m_clock.start();
    emit changed();
    emit progressChanged();
    m_thread = std::thread([this, j] { run(j); });
}

void Stabiliser::cancel()
{
    if (!m_running || m_stop) return;
    m_stop = true;
    m_step = QStringLiteral("Stopping...");
    emit progressChanged();
}

void Stabiliser::over(const std::shared_ptr<Job> &j, const QString &why)
{
    const bool stopped = m_stop;
    if (m_thread.joinable()) m_thread.join();
    m_running = false;
    m_working.clear();
    m_step.clear();
    m_progress = 0;
    m_error = stopped ? QString() : why;
    if (!why.isEmpty() && !stopped) qWarning().noquote() << "Stabiliser:" << why;
    const bool ours = j->out.startsWith(m_dir + QLatin1Char('/'));       // (not when another project was opened)
    if (why.isEmpty() && !stopped && ours) {
        for (auto i = j->results.constBegin(); i != j->results.constEnd(); ++i) j->v[i.key()] = i.value();
        QList<QJsonObject> l = load();
        bool there = false;
        for (QJsonObject &v : l)
            if (v.value(QLatin1String("id")) == j->v.value(QLatin1String("id"))) {
                j->v[QStringLiteral("name")] = v.value(QLatin1String("name"));
                v = j->v;
                there = true;
            }
        if (!there && j->fresh) l << j->v;
        m_error = save(l);
        emit progressChanged();
        emit made(j->v.value(QLatin1String("id")).toString(), j->out);
        return;
    }
    emit changed();
    emit progressChanged();
}

// ---- in the thread ----------------------------------------------------------

void Stabiliser::run(const std::shared_ptr<Job> &j)
{
    QString why;
    try {
        analyse(*j);
        write(*j);
    } catch (const Problem &p) {
        why = p.text;
    } catch (const Stopped &) {
        why = QStringLiteral("Stopped.");
    } catch (const std::bad_alloc &) {
        why = QStringLiteral("There is not enough memory for it: try a shorter part.");
    }
    QMetaObject::invokeMethod(this, [this, j, why] { over(j, why); }, Qt::QueuedConnection);
}

// part: 0..1 of this step, which is from..to of the whole
void Stabiliser::say(const QString &what, double part, double from, double to)
{
    const qint64 now = m_clock.elapsed();
    if (part < 1 && now - m_told < 250) return;
    m_told = now;
    const double p = from + (to - from) * std::clamp(part, 0., 1.);
    const QString left = p > .04 && now > 8000 && p < .995 ? QStringLiteral(", ") + timeLeft(double(now) / 1000 * (1 - p) / p) : QString();
    QMetaObject::invokeMethod(this, [this, p, s = what + left] {
        if (!m_running || m_stop) return;
        m_progress = p;
        m_step = s;
        emit progressChanged();
    }, Qt::QueuedConnection);
}

std::shared_ptr<Stabiliser::Answer> Stabiliser::ask(const QString &model, const std::vector<AiTensor> &inputs)
{
    auto a = std::make_shared<Answer>();
    QList<AiTensor> l;
    for (const AiTensor &t : inputs) l << t;
    QMetaObject::invokeMethod(this, [this, a, model, l] {
        m_worker->submit(model, l, this, [a](const AiResult &r) {
            const std::lock_guard<std::mutex> lock(a->mutex);
            a->result = std::make_shared<AiResult>(r);
            a->there.notify_all();
        }, kTimeoutMs);
    }, Qt::QueuedConnection);
    return a;
}

std::shared_ptr<AiResult> Stabiliser::wait(const std::shared_ptr<Answer> &a)
{
    std::unique_lock<std::mutex> lock(a->mutex);
    while (!a->result) {
        a->there.wait_for(lock, std::chrono::milliseconds(100));
        if (m_stop) throw Stopped();
    }
    if (!a->result->ok) throw Problem{a->result->error};
    const AiTensor *t = a->result->outputs.isEmpty() ? nullptr : &a->result->outputs.first();
    if (!t || t->type != QLatin1String("f32") || t->data.size() != AiMessage::bytesOf(t->type, t->shape)) throw Problem{QStringLiteral("The model's answer cannot be used.")};
    return a->result;
}

void Stabiliser::analyse(Job &j)
{
    Stab::Motion &m = j.m;
    double left = 0;
    if (QFile f(j.motion); f.open(QIODevice::ReadOnly) && unpack(f.readAll(), &m, &j.times, &left)) return;
    m = {};
    j.times.clear();
    j.analysed = j.full ? .5 : .85;
    const QString flow = j.v.value(QLatin1String("flow")).toString(), depth = j.v.value(QLatin1String("depth")).toString();
    const double shrink = std::min(double(kW) / j.width, double(kH) / j.height);
    m.width = int(std::lround(j.width * shrink));
    m.height = int(std::lround(j.height * shrink));
    m.depth.w = (m.width + kCell - 1) / kCell & ~1;
    m.depth.h = (m.height + kCell - 1) / kCell & ~1;
    m.depth.cell = kCell;

    // f1: where everything of a picture is in the next one; f2: in the one after that. The way over the
    // next one must end where the direct one does: what does not (hidden, mistaken) is left out.
    struct Picture { QByteArray planes; std::shared_ptr<Answer> f1, f2; std::shared_ptr<AiResult> r1, r2; };
    std::vector<Stab::Match> matches;
    std::vector<Picture> last;                                       // the last three, the newest at the end
    std::shared_ptr<Answer> distance;
    const auto takeDistance = [&] {
        if (!distance) return;
        const auto r = wait(distance);
        distance.reset();
        const AiTensor &t = r->outputs.first();
        if (t.shape.size() != 3) throw Problem{QStringLiteral("The distance model's answer cannot be used.")};
        // the mean of what lies in each cell
        const int w = int(t.shape[2]), h = int(t.shape[1]);
        const auto *v = reinterpret_cast<const float *>(t.data.constData());
        std::vector<float> o(size_t(m.depth.w) * size_t(m.depth.h));
        for (int y = 0; y < m.depth.h; ++y) for (int x = 0; x < m.depth.w; ++x) {
            const int x0 = std::min(w - 1, x * w / m.depth.w), x1 = std::max(x0 + 1, (x + 1) * w / m.depth.w), y0 = std::min(h - 1, y * h / m.depth.h), y1 = std::max(y0 + 1, (y + 1) * h / m.depth.h);
            double s = 0;
            for (int yy = y0; yy < y1; ++yy) for (int xx = x0; xx < x1; ++xx) s += double(v[size_t(yy) * size_t(w) + size_t(xx)]);
            o[size_t(y) * size_t(m.depth.w) + size_t(x)] = std::isfinite(s) ? float(s / ((x1 - x0) * (y1 - y0))) : 0.f;
        }
        m.depth.of.push_back(std::move(o));
    };
    const auto flowOf = [&](const std::shared_ptr<Answer> &a) {
        const auto r = wait(a);
        if (r->outputs.first().shape != QList<qint64>{1, 2, kH, kW}) throw Problem{QStringLiteral("The motion model's answer cannot be used.")};
        return r;
    };
    const auto values = [](const std::shared_ptr<AiResult> &r) { return reinterpret_cast<const float *>(r->outputs.first().data.constData()); };
    const auto inside = [&m](float x, float y) { return x >= 0 && y >= 0 && x < float(m.width - 1) && y < float(m.height - 1); };
    constexpr int N = kW * kH;
    const auto follow = [&](const float *v, float *x, float *y) {
        const int ix = int(*x), iy = int(*y), k = iy * kW + ix;
        const float s = *x - float(ix), t = *y - float(iy);
        const auto at = [&](const float *l) { return (l[k] * (1 - s) + l[k + 1] * s) * (1 - t) + (l[k + kW] * (1 - s) + l[k + kW + 1] * s) * t; };
        const float dx = at(v), dy = at(v + N);
        *x += dx;
        *y += dy;
    };
    const auto keep = [&](const std::vector<Stab::Match> &l) {
        const size_t n = std::min<size_t>(kPerPair, l.size());
        for (size_t k = 0; k < n; ++k) matches.push_back(l[k * l.size() / n]);         // evenly over the picture
    };
    // the matches of picture i with the next two
    const auto take = [&](int i, const float *f1, const float *next, const float *f2) {
        std::vector<Stab::Match> one, two;
        for (int y = 12; y < m.height - 8; y += 16) for (int x = 12; x < m.width - 8; x += 16) {
            const int k = y * kW + x;
            const float X = float(x) + f1[k], Y = float(y) + f1[k + N], U = float(x) + f2[k], V = float(y) + f2[k + N];
            if (!inside(X, Y) || !inside(U, V)) continue;
            float u = X, v = Y;
            follow(next, &u, &v);
            if (!(std::hypot(u - U, v - V) < 1)) continue;
            one.push_back({float(x), float(y), X, Y, i, i + 1});
            two.push_back({float(x), float(y), U, V, i, i + 2});
        }
        keep(one);
        keep(two);
    };
    const auto tensor = [](const char *name, const QByteArray &d) { return AiTensor{QLatin1String(name), QStringLiteral("f32"), {1, 3, kH, kW}, d}; };
    // the answers for what the newest picture was asked with
    const auto takeFlows = [&] {
        const size_t n = last.size();
        if (n >= 2 && last[n - 2].f1) { last[n - 2].r1 = flowOf(last[n - 2].f1); last[n - 2].f1.reset(); }
        if (n >= 3 && last[n - 3].f2) {
            last[n - 3].r2 = flowOf(last[n - 3].f2);
            last[n - 3].f2.reset();
            take(m.pictures - 3, values(last[n - 3].r1), values(last[n - 2].r1), values(last[n - 3].r2));
        }
    };

    const QString caps = QStringLiteral("video/x-raw,format=BGRx,width=%1,height=%2,pixel-aspect-ratio=1/1").arg(m.width).arg(m.height);
    const double expected = std::max(1., (j.to - j.from) * j.fps);
    const QString what = QStringLiteral("Looking how the camera moves");
    QString unread;
    for (const QStringList &hw : j.hw.isEmpty() ? QList<QStringList>{{}} : QList<QStringList>{j.hw, {}}) {
        MediaFrames::Sequence frames(j.media, hw, [this] { return bool(m_stop); }, caps, true);
        readAll(frames, j.from, j.to, [&](double time, const QImage &view) {
            takeDistance();
            takeFlows();
            const int i = m.pictures++;
            j.times.push_back(time);
            if (view.width() != m.width || view.height() != m.height) throw Problem{QStringLiteral("The picture has another size than it should.")};
            Picture now;
            now.planes.resize(qsizetype(kW) * kH * 3 * 4);
            now.planes.fill(0);
            auto *o = reinterpret_cast<float *>(now.planes.data());
            for (int y = 0; y < m.height; ++y) {
                const auto *l = reinterpret_cast<const QRgb *>(view.constScanLine(y));
                float *r = o + y * kW, *g = r + kW * kH, *b = g + kW * kH;
                for (int x = 0; x < m.width; ++x) { r[x] = float(qRed(l[x])); g[x] = float(qGreen(l[x])); b[x] = float(qBlue(l[x])); }
            }
            distance = ask(depth, {{QStringLiteral("pixel_values"), QStringLiteral("f32"), {1, 3, kDepthIn, kDepthIn}, MaskMath::pixels(view.copy(), {0, 0, double(view.width()), double(view.height())}, kDepthIn, kMean, kDev)}});
            last.push_back(std::move(now));
            if (last.size() > 3) last.erase(last.begin());
            const size_t n = last.size();
            if (n >= 2) last[n - 2].f1 = ask(flow, {tensor("first", last[n - 2].planes), tensor("second", last[n - 1].planes)});
            if (n >= 3) last[n - 3].f2 = ask(flow, {tensor("first", last[n - 3].planes), tensor("second", last[n - 1].planes)});
            say(what, i / expected, 0, j.analysed * .96);
            return !m_stop;
        });
        unread = frames.error();
        // what the hardware decoder refuses the processor may still read
        if (m.pictures || m_stop) break;
    }
    if (m_stop) throw Stopped();
    if (m.pictures < 8) throw Problem{QStringLiteral("The pictures cannot be read: ") + unread};
    takeDistance();
    takeFlows();
    {   // the last two: nothing comes after them, so there and back
        const Picture &a = last[last.size() - 2], &b = last.back();
        const auto back = flowOf(ask(flow, {tensor("first", b.planes), tensor("second", a.planes)}));
        const float *f = values(a.r1);
        std::vector<Stab::Match> one;
        for (int y = 12; y < m.height - 8; y += 16) for (int x = 12; x < m.width - 8; x += 16) {
            const float X = float(x) + f[y * kW + x], Y = float(y) + f[y * kW + x + N];
            if (!inside(X, Y)) continue;
            float u = X, v = Y;
            follow(values(back), &u, &v);
            if (std::hypot(u - float(x), v - float(y)) < 1) one.push_back({float(x), float(y), X, Y, m.pictures - 2, m.pictures - 1});
        }
        keep(one);
    }
    last.clear();

    say(QStringLiteral("Calculating the movement"), 1, 0, j.analysed * .96);
    const auto stop = [this] { return bool(m_stop); };
    const QVariantList k = j.lens.value(QStringLiteral("matrix")).toList(), d = j.lens.value(QStringLiteral("distortion")).toList();
    const double by = m.width / std::max(1., j.lens.value(QStringLiteral("width")).toDouble());
    const bool known = k.size() == 4 && d.size() == 4 && k[0].toDouble() > 1;
    if (known) m.lens = Stab::Lens(k[0].toDouble() * by, {d[0].toDouble(), d[1].toDouble(), d[2].toDouble(), d[3].toDouble()}, k[2].toDouble() * by - .5, k[3].toDouble() * by - .5);
    m.readout = Stab::findReadout(matches, m.pictures, m.width, m.height, &m.lens, !known, stop);
    Stab::scaleDepth(&m.depth, m.lens, m.width, m.height);
    const bool ok = Stab::solve(&m, matches, &left, stop, [&](double p) { say(QStringLiteral("Calculating the movement"), p, j.analysed * .96, j.analysed); });
    if (m_stop) throw Stopped();
    if (!ok || !std::isfinite(left)) throw Problem{QStringLiteral("The camera's movement cannot be found here: too little of the picture can be followed.")};
    j.results[QStringLiteral("readout_ms")] = m.readout / j.fps * 1000;
    j.results[QStringLiteral("lens_f")] = m.lens.f() * j.width / m.width;
    j.results[QStringLiteral("error_points")] = left;
    qInfo().noquote() << QStringLiteral("Stabiliser: %1 pictures, %2 matches, f %3, read-out %4 ms, error %5 points, %6 s")
                             .arg(m.pictures).arg(matches.size()).arg(m.lens.f(), 0, 'f', 1).arg(m.readout / j.fps * 1000, 0, 'f', 1).arg(left, 0, 'f', 2).arg(m_clock.elapsed() / 1000);
    const QByteArray data = pack(m, j.times, left);
    QDir().mkpath(QFileInfo(j.motion).path());
    QSaveFile f(j.motion);
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()) throw Problem{QStringLiteral("The movement cannot be written: ") + f.errorString()};
    if (!unpack(data, &m, &j.times, &left)) throw Problem{QStringLiteral("The movement cannot be read back.")};      // the same numbers now and later
}

void Stabiliser::write(Job &j)
{
    const auto num = [&](const char *k) { return j.v.value(QLatin1String(k)).toDouble(); };
    const Stab::Motion &m = j.m;
    const double aspect = j.v.value(QLatin1String("aspect")).toString() == QLatin1String("16:9") ? 16 / 9. : double(j.width) / j.height;
    // full: as wide as the recording, at most 4K
    int w = aspect >= 1 ? (j.full ? std::min(3840, j.width) : std::min(1280, j.width)) : int(std::lround((j.full ? std::min(3840, j.height) : std::min(1280, j.height)) * aspect));
    w &= ~1;
    const int h = int(std::lround(w / aspect)) & ~1;
    const auto stop = [this] { return bool(m_stop); };
    Stab::Way way;
    const Stab::Wish wish{j.fps, num("smoothing"), num("zoom"), num("bounce")};
    if (!Stab::smooth(m, wish, aspect, &way, stop)) { if (m_stop) throw Stopped(); throw Problem{QStringLiteral("The movement cannot be smoothed.")}; }
    j.results[QStringLiteral("pictures")] = m.pictures;
    j.results[QStringLiteral("tight")] = way.tight;
    j.results[QStringLiteral("empty")] = way.empty;

    QDir().mkpath(QFileInfo(j.out).path());
    const double seconds = m.pictures / j.fps;
    if (const QStorageInfo disk(QFileInfo(j.out).path()); disk.isValid() && double(disk.bytesAvailable()) < seconds * w * h * 1.5 + 2e8)
        throw Problem{QStringLiteral("There is too little space on the project's disk.")};
    const QByteArray heard = sound(j.media, j.times.front(), j.times.front() + seconds, stop);
    if (m_stop) throw Stopped();
    const QString encoder = h264EncoderText(j.device, 12, j.full ? 18 : 20), aac = CodecCheck::preferredAacEncoder(), part = j.out + QStringLiteral(".part");
    if (encoder.isEmpty()) throw Problem{QStringLiteral("No H.264 encoder is available.")};
    const bool withSound = !heard.isEmpty();
    QString quoted = part;
    quoted.replace(QLatin1Char('\\'), QLatin1String("\\\\")).replace(QLatin1Char('"'), QLatin1String("\\\""));
    gint rn = 0, rd = 1;
    const int nearest = int(std::lround(j.fps));
    if (std::abs(j.fps - nearest * 1000. / 1001) < .003) { rn = nearest * 1000; rd = 1001; }
    else gst_util_double_to_fraction(j.fps, &rn, &rd);
    const QString text = QStringLiteral("appsrc name=v format=time is-live=false ! queue max-size-buffers=3 ! videoconvert ! video/x-raw,colorimetry=bt709 ! %1 ! h264parse ! queue ! mux. "
                                        "%2 qtmux name=mux ! filesink location=\"%3\"")
                             .arg(encoder, withSound ? QStringLiteral("appsrc name=a format=time is-live=false max-bytes=0 ! audioconvert ! %1 ! queue max-size-time=0 max-size-bytes=0 max-size-buffers=0 ! mux.").arg(aac.isEmpty() ? QStringLiteral("identity") : aac) : QString(), quoted);
    GError *e = nullptr;
    GstElement *pipeline = gst_parse_launch(text.toUtf8().constData(), &e);
    if (e || !pipeline) {
        const QString why = e ? QString::fromUtf8(e->message) : QString();
        g_clear_error(&e);
        if (pipeline) gst_object_unref(pipeline);
        throw Problem{QStringLiteral("The video cannot be written: ") + why};
    }
    GstBus *bus = gst_element_get_bus(pipeline);
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipeline), "v");
    struct Closing {
        GstElement *p, *v; GstBus *b; QString part;
        void close() { if (!p) return; gst_element_set_state(p, GST_STATE_NULL); gst_object_unref(v); gst_object_unref(b); gst_object_unref(p); p = nullptr; }
        ~Closing() { close(); QFile::remove(part); }
    } closing{pipeline, src, bus, part};
    const auto check = [&](GstMessageType types, GstClockTime ns) {
        GstMessage *msg = gst_bus_timed_pop_filtered(bus, ns, GstMessageType(types | GST_MESSAGE_ERROR));
        if (!msg) return false;
        const bool bad = GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR;
        QString why;
        if (bad) { GError *x = nullptr; gst_message_parse_error(msg, &x, nullptr); why = QString::fromUtf8(x->message); g_error_free(x); }
        gst_message_unref(msg);
        if (bad) throw Problem{QStringLiteral("The video cannot be written: ") + why};
        return true;
    };
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRx", "width", G_TYPE_INT, w, "height", G_TYPE_INT, h,
                                        "framerate", GST_TYPE_FRACTION, rn, rd, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, nullptr);
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    gst_caps_unref(caps);
    if (withSound) {
        GstElement *a = gst_bin_get_by_name(GST_BIN(pipeline), "a");
        caps = gst_caps_new_simple("audio/x-raw", "format", G_TYPE_STRING, "S16LE", "layout", G_TYPE_STRING, "interleaved", "rate", G_TYPE_INT, kRate, "channels", G_TYPE_INT, 2, nullptr);
        gst_app_src_set_caps(GST_APP_SRC(a), caps);
        gst_caps_unref(caps);
        constexpr qsizetype piece = kRate / 10 * 4;
        for (qsizetype i = 0; i < heard.size(); i += piece) {
            const qsizetype n = std::min(piece, heard.size() - i);
            GstBuffer *b = gst_buffer_new_memdup(heard.constData() + i, gsize(n));
            GST_BUFFER_PTS(b) = gst_util_uint64_scale(guint64(i / 4), GST_SECOND, kRate);
            GST_BUFFER_DURATION(b) = gst_util_uint64_scale(guint64(n / 4), GST_SECOND, kRate);
            gst_app_src_push_buffer(GST_APP_SRC(a), b);
        }
        gst_app_src_end_of_stream(GST_APP_SRC(a));
        gst_object_unref(a);
    }
    gst_element_set_state(pipeline, GST_STATE_PLAYING);

    const QString what = j.full ? QStringLiteral("Drawing the pictures in full size") : QStringLiteral("Drawing the pictures");
    const int threads = std::max(2, int(std::thread::hardware_concurrency()) - 2);
    constexpr int kStep = 16;
    int done = 0;
    QString unread;
    for (const QStringList &hw : j.hw.isEmpty() ? QList<QStringList>{{}} : QList<QStringList>{j.hw, {}}) {
        MediaFrames::Sequence frames(j.media, hw, stop, QStringLiteral("video/x-raw,format=BGRx,width=%1,height=%2,pixel-aspect-ratio=1/1").arg(j.width).arg(j.height), true);
        readAll(frames, j.times.front(), j.to, [&](double time, const QImage &view) {
            if (done >= m.pictures) return false;
            // the same pictures as when the movement was looked at
            if (time < j.times[size_t(done)] - .5 / j.fps) return true;
            if (time > j.times[size_t(done)] + .5 / j.fps) throw Problem{QStringLiteral("The pictures of the recording do not follow each other as before.")};
            GstBuffer *b = gst_buffer_new_allocate(nullptr, gsize(w) * gsize(h) * 4, nullptr);
            GstMapInfo map;
            if (!b || !gst_buffer_map(b, &map, GST_MAP_WRITE)) { if (b) gst_buffer_unref(b); throw std::bad_alloc(); }
            const std::vector<float> places = Stab::map(m, way, done, w, h, kStep);
            Stab::draw(view.constBits(), view.width(), view.height(), int(view.bytesPerLine()), map.data, w, h, w * 4, places, kStep, double(view.width()) / m.width, threads);
            gst_buffer_unmap(b, &map);
            GST_BUFFER_PTS(b) = gst_util_uint64_scale(guint64(done), GST_SECOND * guint64(rd), guint64(rn));
            GST_BUFFER_DURATION(b) = gst_util_uint64_scale(1, GST_SECOND * guint64(rd), guint64(rn));
            gst_app_src_push_buffer(GST_APP_SRC(src), b);
            while (!m_stop && gst_app_src_get_current_level_buffers(GST_APP_SRC(src)) > 2) check(GST_MESSAGE_ERROR, 5 * GST_MSECOND);
            say(what, ++done / double(m.pictures), j.analysed, 1);
            return !m_stop;
        });
        unread = frames.error();
        if (done || m_stop) break;
    }
    if (m_stop) throw Stopped();
    if (done < m.pictures) throw Problem{QStringLiteral("The recording could not be read to the end: ") + unread};
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    while (!check(GST_MESSAGE_EOS, 100 * GST_MSECOND)) if (m_stop) throw Stopped();
    closing.close();
    QFile::remove(j.out);
    if (!QFile::rename(part, j.out)) throw Problem{QStringLiteral("The video cannot be put in its place.")};
    j.results[j.full ? QStringLiteral("fullSize") : QStringLiteral("smallSize")] = QJsonArray{w, h};
    qInfo().noquote() << QStringLiteral("Stabiliser: %1x%2, %3 pictures, %4 tight, %5 with an empty edge, %6 s in all").arg(w).arg(h).arg(done).arg(way.tight).arg(way.empty).arg(m_clock.elapsed() / 1000);
}
