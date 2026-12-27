#include "WindowTracker.h"
#include "BackendManager.h"
#include "MediaFrames.h"
#include "TrackMath.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <functional>
#include <gst/app/gstappsink.h>
#include <gst/video/video.h>

namespace {

constexpr int kHeight = 540;             // the picture is followed at this height at most
constexpr double kChunk = 1.0;           // s decoded at once on the way back

struct Frame { double t = 0; TrackMath::Gray g; bool cut = false; };

// The frames of a part of a file, small and grey.
class Frames
{
public:
    Frames(const QString &path, const QStringList &hw, const std::atomic<bool> &stop) : m_hw(hw), m_stop(stop)
    {
        m_pipeline = gst_pipeline_new("windowtracker");
        GstElement *convert = gst_element_factory_make("videoconvert", nullptr);
        GstElement *flip = gst_element_factory_make("videoflip", nullptr);
        GstElement *scale = gst_element_factory_make("videoscale", nullptr);
        m_sink = gst_element_factory_make("appsink", nullptr);
        gst_util_set_object_arg(G_OBJECT(flip), "video-direction", "auto");     // upright as on the timeline
        GstCaps *caps = gst_caps_from_string(QStringLiteral("video/x-raw,format=GRAY8,height=[16,%1],pixel-aspect-ratio=1/1").arg(kHeight).toUtf8());
        g_object_set(m_sink, "caps", caps, "sync", FALSE, "max-buffers", 4, "drop", FALSE, "enable-last-sample", FALSE, nullptr);
        gst_caps_unref(caps);
        GstElement *src = MediaFrames::videoSource(path, &m_hw, convert);
        gst_bin_add_many(GST_BIN(m_pipeline), src, convert, flip, scale, m_sink, nullptr);
        gst_element_link_many(convert, flip, scale, m_sink, nullptr);
        m_bus = gst_element_get_bus(m_pipeline);
        gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
        m_ok = settled();
    }
    ~Frames()
    {
        gst_element_set_state(m_pipeline, GST_STATE_NULL);
        gst_object_unref(m_bus);
        gst_object_unref(m_pipeline);
    }
    Frames(const Frames &) = delete;
    Frames &operator=(const Frames &) = delete;

    bool ok() const { return m_ok; }
    QString error() const { return m_error; }

    // From the frame shown at `from` up to `to`; fn false = enough.
    bool read(double from, double to, const std::function<bool(Frame &)> &fn)
    {
        if (!m_ok) return false;
        gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
        const auto ns = [](double s) { return gint64(std::llround(s * GST_SECOND)); };
        if (!gst_element_seek(m_pipeline, 1.0, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                              GST_SEEK_TYPE_SET, ns(from + 0.0005), GST_SEEK_TYPE_SET, ns(to))) {
            m_error = QStringLiteral("The file cannot be searched.");
            return false;
        }
        if (!settled()) return false;
        gst_element_set_state(m_pipeline, GST_STATE_PLAYING);
        QElapsedTimer quiet;
        quiet.start();
        while (!m_stop) {
            GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(m_sink), 100 * GST_MSECOND);
            if (!s) {
                if (gst_app_sink_is_eos(GST_APP_SINK(m_sink))) return true;
                if (failed()) return false;
                if (quiet.elapsed() > 15000) { m_error = QStringLiteral("The decoder gives no pictures."); return false; }
                continue;
            }
            quiet.restart();
            Frame f = take(s);
            gst_sample_unref(s);
            f.cut = f.t < from + 0.0006;                 // (the seek cuts the frame it lands in)
            if (f.cut) f.t = from;
            if (f.g.w > 0 && !fn(f)) return true;
        }
        return true;
    }

private:
    static Frame take(GstSample *s)
    {
        Frame f;
        GstBuffer *b = gst_sample_get_buffer(s);
        const guint64 st = gst_segment_to_stream_time(gst_sample_get_segment(s), GST_FORMAT_TIME, GST_BUFFER_PTS(b));
        f.t = double(st == GST_CLOCK_TIME_NONE ? GST_BUFFER_PTS(b) : st) / GST_SECOND;
        GstVideoInfo info;
        GstVideoFrame vf;
        if (!gst_video_info_from_caps(&info, gst_sample_get_caps(s)) || !gst_video_frame_map(&vf, &info, b, GST_MAP_READ)) return f;
        f.g.w = GST_VIDEO_FRAME_WIDTH(&vf);
        f.g.h = GST_VIDEO_FRAME_HEIGHT(&vf);
        f.g.p.resize(size_t(f.g.w) * size_t(f.g.h));
        const guint8 *p = static_cast<const guint8 *>(GST_VIDEO_FRAME_PLANE_DATA(&vf, 0));
        for (int y = 0; y < f.g.h; ++y, p += GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0))
            std::copy(p, p + f.g.w, f.g.p.begin() + ptrdiff_t(y) * f.g.w);
        gst_video_frame_unmap(&vf);
        return f;
    }
    bool take(GstMessage *m)
    {
        const bool err = GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR;
        if (err) {
            GError *e = nullptr;
            gst_message_parse_error(m, &e, nullptr);
            m_error = QString::fromUtf8(e->message);
            g_error_free(e);
        }
        gst_message_unref(m);
        return err;
    }
    bool failed()
    {
        GstMessage *m = gst_bus_pop_filtered(m_bus, GST_MESSAGE_ERROR);
        return m && take(m);
    }
    bool settled()
    {
        QElapsedTimer t;
        t.start();
        while (!m_stop) {
            GstMessage *m = gst_bus_timed_pop_filtered(m_bus, 50 * GST_MSECOND, GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
            if (m) return !take(m);
            if (t.elapsed() > 15000) { m_error = QStringLiteral("No answer from the decoder."); return false; }
        }
        return false;
    }

    const QStringList m_hw;
    const std::atomic<bool> &m_stop;
    GstElement *m_pipeline = nullptr, *m_sink = nullptr;
    GstBus *m_bus = nullptr;
    bool m_ok = false;
    QString m_error;
};

struct Job {
    QString path, direction;
    QStringList hw;
    double from = 0, to = 0, at = 0;
    bool oneFrame = false, pan = true, tilt = true;
    TrackMath::Tracker::Options options;
    std::vector<TrackMath::Pt> region;
    TrackMath::Pt centre{0.5, 0.5};
};

QVariantMap track(const Job &j, const std::atomic<bool> &stop, std::atomic<double> &progress)
{
    Frames frames(j.path, j.hw, stop);
    QList<QVariantMap> samples;
    QVariantList lost;
    QString error = frames.error();
    Frame first;
    double W = 0, H = 0;
    const auto region = [&] {
        std::vector<TrackMath::Pt> r;
        for (const auto &p : j.region) r.push_back({j.centre.x * W + p.x * H, j.centre.y * H + p.y * H});
        if (r.empty()) r = {{0, 0}, {W, 0}, {W, H}, {0, H}};
        return r;
    };
    const auto sample = [&](double t, const TrackMath::Move &m, double *turns) {
        const TrackMath::Pt c{j.centre.x * W, j.centre.y * H}, q = m.apply(c);
        double r = -m.angle * 180 / M_PI;
        r += 360 * std::round((*turns - r) / 360);           // more than half a turn goes on
        *turns = r;
        samples.append({{"t", t}, {"x", j.pan ? (q.x - c.x) / W * 100 : 0.0}, {"y", j.tilt ? -(q.y - c.y) / H * 100 : 0.0},
                        {"s", m.scale}, {"r", r}});
    };
    const bool fwd = j.direction != QLatin1String("reverse"), back = j.direction != QLatin1String("forward");
    const double length = (fwd ? j.to - j.at : 0) + (back ? j.at - j.from : 0);
    bool any = true;

    if (frames.ok()) {
        // the frame the region belongs to, and the way forward
        TrackMath::Tracker t;
        double turns = 0;
        int n = 0;
        frames.read(j.at, fwd ? j.to : std::min(j.to, j.at + 0.5), [&](Frame &f) {
            if (n++ == 0) {
                W = f.g.w; H = f.g.h;
                first = f;
                first.t = f.t;
                samples.append({{"t", f.t}, {"x", 0.0}, {"y", 0.0}, {"s", 1.0}, {"r", 0.0}});
                any = t.start(std::move(f.g), region(), j.options);
                return any && fwd;
            }
            if (!t.next(std::move(f.g))) { lost.append(f.t); return false; }
            sample(f.t, t.move(), &turns);
            progress = length > 0 ? (f.t - j.at) / length : 1;
            return !j.oneFrame;
        });
        if (error.isEmpty()) error = frames.error();
    }
    if (back && any && error.isEmpty() && W > 0) {
        TrackMath::Tracker t;
        double turns = 0;
        t.start(first.g, region(), j.options);
        const double done = fwd ? j.to - j.at : 0;
        bool on = true;
        for (double hi = first.t; on && hi > j.from + 1e-4 && !stop;) {
            const double lo = std::max(j.from, hi - kChunk);
            std::vector<Frame> part;
            if (!frames.read(lo, hi, [&](Frame &f) { if (f.t < hi - 1e-3) part.push_back(std::move(f)); return true; })) break;
            if (stop) break;
            // the frame at the border comes whole with the next part
            const bool border = lo > j.from && part.size() > 1 && part.front().cut;
            if (border) part.erase(part.begin());
            const double next = part.empty() ? lo : part.front().t;
            for (auto f = part.rbegin(); on && f != part.rend(); ++f) {
                const double ft = f->t;
                if (!t.next(std::move(f->g))) { lost.append(ft); on = false; break; }
                sample(ft, t.move(), &turns);
                progress = length > 0 ? (done + j.at - ft) / length : 1;
                on = !j.oneFrame && !stop;
            }
            if (part.empty() && lo <= j.from + 1e-4) break;
            hi = border ? next : lo;
        }
        if (error.isEmpty()) error = frames.error();
    }
    if (error.isEmpty() && W <= 0 && !stop) error = QStringLiteral("There is no picture at this time.");
    if (error.isEmpty() && !any) error = QStringLiteral("There is nothing in the window that could be followed: it needs some detail in it.");
    std::sort(samples.begin(), samples.end(), [](const QVariantMap &a, const QVariantMap &b) { return a["t"].toDouble() < b["t"].toDouble(); });
    QVariantList out;
    for (const QVariantMap &s : std::as_const(samples)) out.append(s);
    return {{"samples", out}, {"lost", lost}, {"stopped", bool(stop)}, {"error", error}};
}

} // namespace

WindowTracker::WindowTracker(QObject *parent) : QObject(parent), m_timer(new QTimer(this))
{
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, [this] {
        const double p = std::clamp(m_at->load(), 0.0, 1.0);
        if (p == m_progress) return;
        m_progress = p;
        emit progressChanged();
    });
}

WindowTracker::~WindowTracker()
{
    m_stop = true;
    if (m_thread.joinable()) m_thread.join();
}

bool WindowTracker::start(const QVariantMap &o)
{
    if (m_running) return false;
    if (m_thread.joinable()) m_thread.join();
    Job j;
    j.path = o.value("path").toString();
    if (j.path.startsWith(QLatin1String("file:"))) j.path = QUrl(j.path).toLocalFile();
    j.direction = o.value("direction").toString();
    j.from = o.value("from").toDouble();
    j.to = o.value("to").toDouble();
    j.at = std::clamp(o.value("at").toDouble(), j.from, std::max(j.from, j.to));
    j.oneFrame = o.value("oneFrame").toBool();
    j.pan = o.value("pan", true).toBool();
    j.tilt = o.value("tilt", true).toBool();
    j.options.zoom = o.value("zoom", true).toBool();
    j.options.rotate = o.value("rotate", true).toBool();
    for (const QVariant &v : o.value("region").toList()) {
        const QVariantList p = v.toList();
        if (p.size() >= 2) j.region.push_back({p[0].toDouble(), p[1].toDouble()});
    }
    if (const QVariantList c = o.value("centre").toList(); c.size() >= 2) j.centre = {c[0].toDouble(), c[1].toDouble()};
    if (m_backend && m_backend->thumbnailDecodeEffective() != QLatin1String("cpu")) j.hw = m_backend->thumbnailDecodeElements();
    m_stop = false;
    *m_at = 0;
    m_progress = 0;
    m_running = true;
    m_timer->start();
    emit progressChanged();
    emit runningChanged();
    m_thread = std::thread([this, j, at = m_at]() mutable {
        QVariantMap r;
        if (!QFileInfo::exists(j.path)) r = {{"samples", QVariantList()}, {"error", QStringLiteral("The clip's media file is not there.")}};
        else r = track(j, m_stop, *at);
        // what the hardware decoder refuses the processor may still read
        if (!j.hw.isEmpty() && r.value("samples").toList().isEmpty() && !m_stop) { j.hw.clear(); r = track(j, m_stop, *at); }
        QMetaObject::invokeMethod(this, [this, r] { end(r); }, Qt::QueuedConnection);
    });
    return true;
}

void WindowTracker::stop() { m_stop = true; }

void WindowTracker::end(const QVariantMap &result)
{
    if (m_thread.joinable()) m_thread.join();
    m_timer->stop();
    m_running = false;
    m_progress = 0;
    emit progressChanged();
    emit runningChanged();
    emit finished(result);
}
