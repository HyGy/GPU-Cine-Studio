#include "MediaFrames.h"
#include "GstElementDiscovery.h"

#include <QElapsedTimer>
#include <QUrl>

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <algorithm>
#include <cmath>

namespace MediaFrames {

namespace {

// Video decoders. A GPU decoder (nvcodec, va) is only accepted when it belongs
// to the chosen device (its factory name is in the allowed set). A software
// decoder is rejected while the chosen device has a decoder for the very caps
// at hand - the ranks decide otherwise (the preview's backend may have demoted
// this device's decoders below the software ones) - and accepted for a codec
// the device cannot decode. GstAutoplugSelectResult is a plugin-private enum:
// 0 try, 1 expose, 2 skip.
constexpr int kAutoplugTry = 0, kAutoplugSkip = 2;
int onAutoplugSelect(GstElement *, GstPad *, GstCaps *caps, GstElementFactory *factory, gpointer userData)
{
    const auto *allowed = static_cast<const QStringList *>(userData);
    if (!gst_element_factory_list_is_type(factory, GST_ELEMENT_FACTORY_TYPE_DECODER | GST_ELEMENT_FACTORY_TYPE_MEDIA_VIDEO))
        return kAutoplugTry;
    if (GstElementDiscovery::backendOfFeature(GST_PLUGIN_FEATURE(factory)) != QLatin1String("cpu"))
        return allowed->contains(QString::fromUtf8(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory))))
                   ? kAutoplugTry : kAutoplugSkip;
    for (const QString &name : *allowed) {
        GstElementFactory *hw = gst_element_factory_find(name.toUtf8().constData());
        if (!hw) continue;
        const bool can = gst_element_factory_can_sink_any_caps(hw, caps);
        gst_object_unref(hw);
        if (can) return kAutoplugSkip;
    }
    return kAutoplugTry;
}

void onPadAdded(GstElement *, GstPad *pad, gpointer userData)
{
    GstElement *convert = GST_ELEMENT(userData);
    GstPad *sink = gst_element_get_static_pad(convert, "sink");
    if (sink && !gst_pad_is_linked(sink)) {
        GstCaps *caps = gst_pad_get_current_caps(pad);
        if (!caps) caps = gst_pad_query_caps(pad, nullptr);
        const bool video = caps && gst_caps_get_size(caps) > 0
            && g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "video/");
        // nvcodec decoders only output CUDA memory: download it to system
        // memory (the small thumbnail frame) before the software converter.
        const bool cuda = video && gst_caps_features_contains(gst_caps_get_features(caps, 0), "memory:CUDAMemory");
        if (caps) gst_caps_unref(caps);
        if (video && cuda) {
            GstElement *dl = gst_element_factory_make("cudadownload", nullptr);
            GstElement *pipeline = convert ? GST_ELEMENT(gst_element_get_parent(convert)) : nullptr;
            if (dl && pipeline) {
                gst_bin_add(GST_BIN(pipeline), dl);
                gst_element_sync_state_with_parent(dl);
                GstPad *dlSink = gst_element_get_static_pad(dl, "sink");
                GstPad *dlSrc = gst_element_get_static_pad(dl, "src");
                gst_pad_link(dlSrc, sink);
                gst_pad_link(pad, dlSink);
                gst_object_unref(dlSink);
                gst_object_unref(dlSrc);
            } else if (dl) {
                gst_object_unref(dl);
            }
            if (pipeline) gst_object_unref(pipeline);
        } else if (video) {
            gst_pad_link(pad, sink);
        }
    }
    if (sink) gst_object_unref(sink);
}

} // namespace

GstElement *videoSource(const QString &path, const QStringList *hwElements, GstElement *convert)
{
    GstElement *src = gst_element_factory_make("uridecodebin", nullptr);
    if (!src) return nullptr;
    // System memory; a chosen NVIDIA device additionally may deliver CUDA memory
    // (nvcodec has no system-memory output), downloaded in onPadAdded.
    GstCaps *rawCaps = gst_caps_from_string(
        hwElements->isEmpty() ? "video/x-raw" : "video/x-raw; video/x-raw(memory:CUDAMemory)");
    g_object_set(src, "uri", QUrl::fromLocalFile(path).toEncoded().constData(), "caps", rawCaps, nullptr);
    gst_caps_unref(rawCaps);
    g_signal_connect(src, "pad-added", G_CALLBACK(onPadAdded), convert);
    g_signal_connect(src, "autoplug-select", G_CALLBACK(onAutoplugSelect), const_cast<QStringList *>(hwElements));
    return src;
}

QString decoderNames(GstElement *pipeline)
{
    QStringList names;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    GValue v = G_VALUE_INIT;
    bool done = false;
    while (!done) {
        switch (gst_iterator_next(it, &v)) {
        case GST_ITERATOR_OK: {
            GstElement *e = GST_ELEMENT(g_value_get_object(&v));
            if (GstElementFactory *f = gst_element_get_factory(e)) {
                const gchar *klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
                if (klass && g_strrstr(klass, "Decoder") && g_strrstr(klass, "Video"))
                    names << QString::fromUtf8(GST_OBJECT_NAME(f));
            }
            g_value_reset(&v);
            break;
        }
        case GST_ITERATOR_RESYNC: gst_iterator_resync(it); names.clear(); break;
        default: done = true; break;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return names.join(QLatin1Char(','));
}

Reader::Reader(const QString &path, const QStringList &hwElements, std::function<bool()> stopped)
    : m_hw(hwElements), m_stopped(std::move(stopped))
{
    m_pipeline = gst_pipeline_new("mediaframes");
    GstElement *convert = gst_element_factory_make("videoconvert", nullptr);
    GstElement *flip = gst_element_factory_make("videoflip", nullptr);
    m_sink = gst_element_factory_make("appsink", nullptr);
    GstElement *src = videoSource(path, &m_hw, convert);
    // upright as on the timeline (GES turns by the same tag)
    gst_util_set_object_arg(G_OBJECT(flip), "video-direction", "auto");
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "BGRA", nullptr);
    g_object_set(m_sink, "caps", caps, "sync", FALSE, "max-buffers", 1, "drop", FALSE, "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(caps);
    gst_bin_add_many(GST_BIN(m_pipeline), src, convert, flip, m_sink, nullptr);
    gst_element_link_many(convert, flip, m_sink, nullptr);
    m_bus = gst_element_get_bus(m_pipeline);
    gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
    m_ok = settled();
    gint64 d = 0;
    if (m_ok && gst_element_query_duration(m_pipeline, GST_FORMAT_TIME, &d) && d > 0) m_duration = double(d) / GST_SECOND;
}

Reader::~Reader()
{
    gst_element_set_state(m_pipeline, GST_STATE_NULL);
    gst_object_unref(m_bus);
    gst_object_unref(m_pipeline);
}

QString Reader::decoders() const { return decoderNames(m_pipeline); }

bool Reader::settled()
{
    QElapsedTimer t;
    t.start();
    while (!m_stopped()) {
        GstMessage *m = gst_bus_timed_pop_filtered(m_bus, 50 * GST_MSECOND, GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
        if (!m) {
            if (t.elapsed() < 10000) continue;
            m_error = QStringLiteral("no answer from the decoder");
            return false;
        }
        const bool ok = GST_MESSAGE_TYPE(m) == GST_MESSAGE_ASYNC_DONE;
        if (!ok) {
            GError *e = nullptr;
            gst_message_parse_error(m, &e, nullptr);
            m_error = QString::fromUtf8(e->message);
            g_error_free(e);
        }
        gst_message_unref(m);
        return ok;
    }
    m_error = QStringLiteral("cancelled");
    return false;
}

QImage Reader::pull()
{
    GstSample *sample = gst_app_sink_try_pull_preroll(GST_APP_SINK(m_sink), 2 * GST_SECOND);
    if (!sample) return {};          // behind the last frame
    QImage out;
    GstVideoInfo info;
    GstVideoFrame frame;
    if (gst_video_info_from_caps(&info, gst_sample_get_caps(sample))
        && gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
        const QImage view(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)), GST_VIDEO_FRAME_WIDTH(&frame),
                          GST_VIDEO_FRAME_HEIGHT(&frame), GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0), QImage::Format_ARGB32);
        const int w = int(std::lround(double(view.width()) * info.par_n / std::max(1, info.par_d)));
        out = w == view.width() ? view.copy() : view.scaled(std::max(1, w), view.height(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return out;
}

QImage Reader::seekTo(double seconds)
{
    // half a millisecond in: times are rounded, the frame before must not win
    if (!gst_element_seek_simple(m_pipeline, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
                                 gint64(std::llround((seconds + 0.0005) * GST_SECOND)))) {
        m_error = QStringLiteral("the file cannot be searched");
        return {};
    }
    if (!settled()) { m_ok = false; return {}; }
    return pull();
}

QImage Reader::at(double seconds, bool *clamped)
{
    *clamped = false;
    if (!m_ok) return {};
    if (m_duration <= 0) return pull();          // a still picture
    *clamped = seconds >= m_duration;
    // The picture often ends a little before the sound / the container.
    for (const double back : {0.0, 0.02, 0.05, 0.1, 0.25, 0.5, 1.0, 3.0}) {
        const double t = std::max(0.0, std::min(seconds, m_duration) - back);
        const QImage img = seekTo(t);
        if (!img.isNull() || !m_ok) return img;
        *clamped = true;
        if (t <= 0) break;
    }
    if (m_error.isEmpty()) m_error = QStringLiteral("no picture at this time");
    return {};
}

// ---- Sequence ---------------------------------------------------------------

Sequence::Sequence(const QString &path, const QStringList &hw, std::function<bool()> stopped, const QString &want, bool fine)
    : m_hw(hw), m_stopped(std::move(stopped))
{
    m_pipeline = gst_pipeline_new("mediasequence");
    GstElement *convert = gst_element_factory_make("videoconvert", nullptr);
    GstElement *flip = gst_element_factory_make("videoflip", nullptr);
    GstElement *scale = gst_element_factory_make("videoscale", nullptr);
    m_sink = gst_element_factory_make("appsink", nullptr);
    gst_util_set_object_arg(G_OBJECT(flip), "video-direction", "auto");     // upright as on the timeline
    if (fine) gst_util_set_object_arg(G_OBJECT(scale), "method", "bilinear2");
    GstCaps *caps = gst_caps_from_string(want.toUtf8().constData());
    g_object_set(m_sink, "caps", caps, "sync", FALSE, "max-buffers", 4, "drop", FALSE, "enable-last-sample", FALSE, nullptr);
    gst_caps_unref(caps);
    GstElement *src = videoSource(path, &m_hw, convert);
    gst_bin_add_many(GST_BIN(m_pipeline), src, convert, flip, scale, m_sink, nullptr);
    gst_element_link_many(convert, flip, scale, m_sink, nullptr);
    m_bus = gst_element_get_bus(m_pipeline);
    gst_element_set_state(m_pipeline, GST_STATE_PAUSED);
    m_ok = settled();
}

Sequence::~Sequence()
{
    gst_element_set_state(m_pipeline, GST_STATE_NULL);
    gst_object_unref(m_bus);
    gst_object_unref(m_pipeline);
}

bool Sequence::read(double from, double to, const std::function<bool(double, const QImage &, bool)> &fn)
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
    while (!m_stopped()) {
        GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(m_sink), 100 * GST_MSECOND);
        if (!s) {
            if (gst_app_sink_is_eos(GST_APP_SINK(m_sink))) return true;
            GstMessage *m = gst_bus_pop_filtered(m_bus, GST_MESSAGE_ERROR);
            if (m && isError(m)) return false;
            if (quiet.elapsed() > 15000) { m_error = QStringLiteral("The decoder gives no pictures."); return false; }
            continue;
        }
        GstBuffer *b = gst_sample_get_buffer(s);
        const guint64 st = gst_segment_to_stream_time(gst_sample_get_segment(s), GST_FORMAT_TIME, GST_BUFFER_PTS(b));
        double at = double(st == GST_CLOCK_TIME_NONE ? GST_BUFFER_PTS(b) : st) / GST_SECOND;
        const bool cut = at < from + 0.0006;                 // (the seek cuts the frame it lands in)
        if (cut) at = from;
        bool on = true;
        GstVideoInfo info;
        GstVideoFrame f;
        if (gst_video_info_from_caps(&info, gst_sample_get_caps(s)) && gst_video_frame_map(&f, &info, b, GST_MAP_READ)) {
            const QImage view(static_cast<const uchar *>(GST_VIDEO_FRAME_PLANE_DATA(&f, 0)), GST_VIDEO_FRAME_WIDTH(&f), GST_VIDEO_FRAME_HEIGHT(&f),
                              GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0), GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_GRAY8 ? QImage::Format_Grayscale8 : QImage::Format_RGB32);
            on = fn(at, view, cut);
            gst_video_frame_unmap(&f);
        }
        gst_sample_unref(s);
        if (!on) return true;
        quiet.restart();
    }
    return true;
}

bool Sequence::isError(GstMessage *m)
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

bool Sequence::settled()
{
    QElapsedTimer t;
    t.start();
    while (!m_stopped()) {
        GstMessage *m = gst_bus_timed_pop_filtered(m_bus, 50 * GST_MSECOND, GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_ERROR));
        if (m) return !isError(m);
        if (t.elapsed() > 15000) { m_error = QStringLiteral("No answer from the decoder."); return false; }
    }
    return false;
}

} // namespace MediaFrames
