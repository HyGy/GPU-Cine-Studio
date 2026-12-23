// PROTOTYPE harness: see run.py. Prints one JSON-like RESULT line per measure.
#include "nested_source.h"
#include "nested_bridge.h"
#include "proto_timeline.h"
#include "core/ClipEffects.h"
#include "core/TimeConv.h"
#include "core/cpu/gstcsgrade.h"
#include "core/cpu/gstcsgradegraph.h"
#include "core/cpu/gstcsrgbtoyuv.h"
#include "core/gl/gstglbalance.h"
#include "core/gl/gstglbrightcontrast.h"
#include "core/gl/gstglchroma.h"
#include "core/gl/gstglcurves.h"
#include "core/gl/gstglgamma.h"
#include "core/gl/gstglgrade.h"
#include "core/gl/gstglgradegraph.h"
#include "core/gl/gstgllut3d.h"
#include "core/gl/gstgloverlay.h"
#include "core/gl/gstglwipe.h"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <gst/app/gstappsink.h>
#include <gst/pbutils/encoding-profile.h>
#include <unistd.h>
static void gst_sample_replace(GstSample **o, GstSample *n) { gst_mini_object_replace((GstMiniObject **)o, GST_MINI_OBJECT_CAST(n)); }

using namespace Proto;
static double now() { return g_get_monotonic_time() / 1000.0; }
static long rssKb()
{
    QFile f("/proc/self/statm"); (void)f.open(QIODevice::ReadOnly);
    return f.readAll().split(' ')[1].toLong() * (sysconf(_SC_PAGESIZE) / 1024);
}

struct Sink { GstSample *shown = nullptr; FILE *raw = nullptr, *pts = nullptr; std::atomic<int> frames{0}; std::atomic<double> last{0}, maxGap{0}; std::atomic<int> late{0}; };
static GstFlowReturn onSample(GstAppSink *s, gpointer u, bool preroll)
{
    Sink *k = static_cast<Sink *>(u);
    GstSample *smp = preroll ? gst_app_sink_pull_preroll(s) : gst_app_sink_pull_sample(s);
    if (!smp) return GST_FLOW_EOS;
    if (preroll) { gst_sample_replace(&k->shown, smp); }
    if (!preroll) {
        GstBuffer *b = gst_sample_get_buffer(smp);
        const double t = now();
        if (k->last > 0 && t - k->last > 90 && g_getenv("NESTED_GAPS")) g_print("gap %.0f ms before frame %d\n", t - k->last, k->frames.load());
        if (k->last > 0) k->maxGap = qMax(k->maxGap.load(), t - k->last);
        k->last = t;
        ++k->frames;
        if (k->raw) {
            GstMapInfo m;
            if (gst_buffer_map(b, &m, GST_MAP_READ)) { fwrite(m.data, 1, m.size, k->raw); gst_buffer_unmap(b, &m); }
            fprintf(k->pts, "%" G_GUINT64_FORMAT "\n",
                    gst_segment_to_stream_time(gst_sample_get_segment(smp), GST_FORMAT_TIME, GST_BUFFER_PTS(b)));
        }
    }
    gst_sample_unref(smp);
    return GST_FLOW_OK;
}
static GstFlowReturn onNew(GstAppSink *s, gpointer u) { return onSample(s, u, false); }
static GstFlowReturn onPreroll(GstAppSink *s, gpointer u) { return onSample(s, u, true); }

static GstElement *makeSink(const char *desc, Sink *k, bool sync)
{
    GError *e = nullptr;
    GstElement *bin = gst_parse_bin_from_description(desc, TRUE, &e);
    if (!bin) { g_printerr("%s\n", e->message); exit(2); }
    GstElement *a = gst_bin_get_by_name(GST_BIN(bin), "s");
    g_object_set(a, "sync", sync, "max-buffers", 4, "qos", sync, nullptr);
    GstAppSinkCallbacks cb = {}; cb.new_sample = onNew; cb.new_preroll = onPreroll;
    gst_app_sink_set_callbacks(GST_APP_SINK(a), &cb, k, nullptr);
    gst_object_unref(a);
    return bin;
}

// Waits for EOS / ASYNC_DONE; false on error or timeout.
static bool waitMsg(GstElement *p, GstMessageType want, int sec, const char *what)
{
    GstBus *bus = gst_element_get_bus(p);
    GstMessage *m = gst_bus_timed_pop_filtered(bus, sec * GST_SECOND, GstMessageType(want | GST_MESSAGE_ERROR));
    gst_object_unref(bus);
    if (!m) { g_print("RESULT timeout %s\n", what); return false; }
    const bool ok = GST_MESSAGE_TYPE(m) != GST_MESSAGE_ERROR;
    if (!ok) { GError *e; gchar *d; gst_message_parse_error(m, &e, &d); g_print("RESULT error %s: %s %s\n", what, e->message, d); }
    gst_message_unref(m);
    return ok;
}

// As in the app: one GL display and one "application" context every pipeline shares with.
#include <gst/gl/gl.h>
static GstGLDisplay *gDisplay; static GstGLContext *gContext;
static void shareGl(GstElement *pipe)
{
    if (!gDisplay) {
        gDisplay = gst_gl_display_new();
        GError *e = nullptr;
        gst_gl_display_create_context(gDisplay, nullptr, &gContext, &e);
        gst_gl_display_add_context(gDisplay, gContext);
    }
    GstContext *c = gst_context_new(GST_GL_DISPLAY_CONTEXT_TYPE, TRUE);
    gst_context_set_gl_display(c, gDisplay);
    gst_element_set_context(pipe, c); gst_context_unref(c);
    c = gst_context_new("gst.gl.app_context", TRUE);
    gst_structure_set(gst_context_writable_structure(c), "context", GST_TYPE_GL_CONTEXT, gContext, nullptr);
    gst_element_set_context(pipe, c); gst_context_unref(c);
}

struct Rig {
    GstElement *pipe; GESTimeline *tl; Sink v, a;
    Rig(Project &p, const QString &id, bool sync, const QString &out, bool download)
    {
        if (!out.isEmpty()) {
            v.raw = fopen(qPrintable(out + "/v.raw"), "w"); v.pts = fopen(qPrintable(out + "/v.pts"), "w");
            a.raw = fopen(qPrintable(out + "/a.raw"), "w"); a.pts = fopen(qPrintable(out + "/a.pts"), "w");
        }
        tl = build(p, id);
        pipe = GST_ELEMENT(ges_pipeline_new());
        if (p.gl) shareGl(pipe);
        const char *vd = !download ? "appsink name=s"
            : p.gl ? "gldownload ! video/x-raw,format=RGBA ! appsink name=s" : "identity ! video/x-raw,format=RGBA ! appsink name=s";
        ges_pipeline_preview_set_video_sink(GES_PIPELINE(pipe), makeSink(vd, &v, sync));
        ges_pipeline_preview_set_audio_sink(GES_PIPELINE(pipe),
            makeSink("audioconvert ! audioresample ! audio/x-raw,format=F32LE,rate=48000,channels=2,layout=interleaved ! appsink name=s", &a, sync));
        ges_pipeline_set_timeline(GES_PIPELINE(pipe), tl);
        ges_pipeline_set_mode(GES_PIPELINE(pipe), GES_PIPELINE_MODE_PREVIEW);
    }
    bool pause() { gst_element_set_state(pipe, GST_STATE_PAUSED); return waitMsg(pipe, GST_MESSAGE_ASYNC_DONE, 20, "pause"); }
    bool seek(GstClockTime t)
    {
        GstBus *bus = gst_element_get_bus(pipe);
        while (GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ASYNC_DONE)) gst_message_unref(m);
        gst_object_unref(bus);
        if (!gst_element_seek_simple(pipe, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), t)) {
            g_print("RESULT seek refused\n"); return false;
        }
        return waitMsg(pipe, GST_MESSAGE_ASYNC_DONE, 10, "seek");
    }
    bool grab(FILE *f)
    {
        GstSample *smp = v.shown ? gst_sample_ref(v.shown) : nullptr;
        if (!smp) return false;
        GstMapInfo m; GstBuffer *b = gst_sample_get_buffer(smp);
        gst_buffer_map(b, &m, GST_MAP_READ); fwrite(m.data, 1, m.size, f); gst_buffer_unmap(b, &m);
        gst_sample_unref(smp);
        return true;
    }
    ~Rig()
    {
        gst_element_set_state(pipe, GST_STATE_NULL);
        if (g_getenv("NESTED_DEBUG")) {
            GList *ts = ges_timeline_get_tracks(tl);
            for (GList *t = ts; t; t = t->next) {
                GList *es = ges_track_get_elements(GES_TRACK(t->data));
                for (GList *e = es; e; e = e->next) {
                    GstElement *n = ges_track_element_get_nleobject(GES_TRACK_ELEMENT(e->data));
                    if (GST_STATE(n) != GST_STATE_NULL)
                        g_printerr("after NULL: %s is %s parent %s\n", GST_OBJECT_NAME(n), gst_element_state_get_name(GST_STATE(n)),
                                   GST_OBJECT_PARENT(n) ? GST_OBJECT_NAME(GST_OBJECT_PARENT(n)) : "-");
                }
                g_list_free_full(es, gst_object_unref);
            }
            g_list_free_full(ts, gst_object_unref);
            g_printerr("refs: pipe %d timeline %d\n", GST_OBJECT_REFCOUNT_VALUE(pipe), GST_OBJECT_REFCOUNT_VALUE(tl));
        }
        gst_object_unref(pipe);
        gst_sample_replace(&v.shown, nullptr); gst_sample_replace(&a.shown, nullptr);
        for (FILE *f : {v.raw, v.pts, a.raw, a.pts}) if (f) fclose(f);
    }
};

static void clipsWalk(GESTimeline *tl, const std::function<bool(GESClip *)> &fn)
{
    GList *ls = ges_timeline_get_layers(tl);
    bool go = true;
    for (GList *l = ls; l && go; l = l->next) {
        GList *cs = ges_layer_get_clips(GES_LAYER(l->data));
        for (GList *c = cs; c && go; c = c->next) go = fn(GES_CLIP(c->data));
        g_list_free_full(cs, gst_object_unref);
    }
    g_list_free_full(ls, gst_object_unref);
}
static GESClip *findClip(GESTimeline *tl, const char *id)
{
    GESClip *r = nullptr;
    clipsWalk(tl, [&](GESClip *c) { if (!g_strcmp0((char *)g_object_get_data(G_OBJECT(c), "clip-id"), id)) { r = c; return false; } return true; });
    return r;
}

static GstElement *cpuOrGlRenderFilter(bool gl, Sink *)
{
    return gst_parse_bin_from_description(gl ? "gldownload ! video/x-raw,format=RGBA ! identity name=tap ! videoconvert ! video/x-raw,format=I420"
                                             : "video/x-raw,format=RGBA ! identity name=tap ! videoconvert ! video/x-raw,format=I420", TRUE, nullptr);
}
static GstPadProbeReturn tapProbe(GstPad *, GstPadProbeInfo *info, gpointer u)
{
    Sink *k = static_cast<Sink *>(u);
    GstMapInfo m; GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    if (gst_buffer_map(b, &m, GST_MAP_READ)) { fwrite(m.data, 1, m.size, k->raw); gst_buffer_unmap(b, &m); }
    fprintf(k->pts, "%" G_GUINT64_FORMAT "\n", GST_BUFFER_PTS(b)); ++k->frames;
    return GST_PAD_PROBE_OK;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCommandLineParser cl;
    for (const char *n : {"project", "timeline", "out", "frames", "seeks", "play", "cycles", "queue-ms", "edit", "inner"})
        cl.addOption(QCommandLineOption(n, n, "v"));
    for (const char *n : {"flat", "cpu", "opaque", "premul", "dump", "render", "speed", "gessrc"}) cl.addOption(QCommandLineOption(n));
    cl.process(app);
    Project p;
    if (!load(cl.value("project"), p)) return 2;
    p.gl = !cl.isSet("cpu"); p.nested = !cl.isSet("flat"); p.transparent = !cl.isSet("opaque");
    qputenv("GES_GL_MODE", p.gl ? "1" : "0");
    gcs_nested_unpremultiply = !cl.isSet("premul");
    gcs_nested_use_bridge = !cl.isSet("gessrc");
    gcs_nested_queue_ns = cl.value("queue-ms").toULongLong() * GST_MSECOND;
    if (cl.isSet("queue-ms")) gcs_nested_bridge_buffers = qMax(1, cl.value("queue-ms").toInt() / 40);
    gst_init(&argc, &argv); ges_init();
    gst_gl_lut3d_register(); gst_gl_curves_register(); gst_gl_grade_register(); gst_cs_grade_register();
    gst_gl_grade_graph_register(); gst_cs_grade_graph_register(); gst_cs_rgb_to_yuv_register();
    gst_gl_bright_contrast_register(); gst_gl_balance_register(); gst_gl_gamma_register(); gst_gl_overlay_register();
    gst_gl_chroma_register(); gst_gl_wipe_register();
    const QString id = cl.value("timeline"), out = cl.value("out");
    if (hasCycle(p, id)) { g_print("RESULT cycle\n"); return 3; }
    const GstClockTime frame = gst_util_uint64_scale(GST_SECOND, p.fpsD, p.fpsN);

    if (cl.isSet("dump") || cl.isSet("speed")) {
        const double t0 = now();
        Rig r(p, id, false, out, cl.isSet("dump"));
        const double t1 = now();
        if (!r.pause()) return 1;
        const double t2 = now();
        gst_element_set_state(r.pipe, GST_STATE_PLAYING);
        if (!waitMsg(r.pipe, GST_MESSAGE_EOS, 90, "eos")) return 1;
        const double t3 = now();
        g_print("RESULT dump frames=%d build=%.0f preroll=%.0f fps=%.1f rssMB=%ld\n", r.v.frames.load(), t1 - t0, t2 - t1,
                r.v.frames * 1000.0 / (t3 - t2), rssKb() / 1024);
    }
    if (cl.isSet("render")) {
        Sink k; k.raw = fopen(qPrintable(out + "/v.raw"), "w"); k.pts = fopen(qPrintable(out + "/v.pts"), "w");
        GESTimeline *tl = build(p, id);
        GstElement *pipe = GST_ELEMENT(ges_pipeline_new());
        if (p.gl) shareGl(pipe);
        GstElement *f = cpuOrGlRenderFilter(p.gl, &k);
        GstElement *tap = gst_bin_get_by_name(GST_BIN(f), "tap");
        GstPad *pad = gst_element_get_static_pad(tap, "src");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, tapProbe, &k, nullptr);
        gst_object_unref(pad); gst_object_unref(tap);
        g_object_set(pipe, "render-video-filter", f, nullptr);
        ges_pipeline_set_timeline(GES_PIPELINE(pipe), tl);
        GstCaps *c = gst_caps_from_string("video/x-matroska");
        GstEncodingContainerProfile *cp = gst_encoding_container_profile_new("m", nullptr, c, nullptr); gst_caps_unref(c);
        c = gst_caps_from_string("video/x-h264"); GstCaps *rc = gst_caps_from_string("video/x-raw,format=I420");
        GstEncodingVideoProfile *vp = gst_encoding_video_profile_new(c, nullptr, rc, 0); gst_caps_unref(c); gst_caps_unref(rc);
        gst_encoding_video_profile_set_variableframerate(vp, TRUE);
        gst_encoding_profile_set_preset_name(GST_ENCODING_PROFILE(vp), "x264enc");
        gst_encoding_container_profile_add_profile(cp, GST_ENCODING_PROFILE(vp));
        c = gst_caps_from_string("audio/x-opus");
        gst_encoding_container_profile_add_profile(cp, GST_ENCODING_PROFILE(gst_encoding_audio_profile_new(c, nullptr, nullptr, 0))); gst_caps_unref(c);
        gchar *uri = gst_filename_to_uri(qPrintable(out + "/r.mkv"), nullptr);
        ges_pipeline_set_render_settings(GES_PIPELINE(pipe), uri, GST_ENCODING_PROFILE(cp)); g_free(uri);
        gst_encoding_profile_unref(GST_ENCODING_PROFILE(cp));
        // the unused preview sinks would open a window otherwise
        ges_pipeline_preview_set_video_sink(GES_PIPELINE(pipe), gst_element_factory_make("fakesink", nullptr));
        ges_pipeline_preview_set_audio_sink(GES_PIPELINE(pipe), gst_element_factory_make("fakesink", nullptr));
        ges_pipeline_set_mode(GES_PIPELINE(pipe), GES_PIPELINE_MODE_RENDER);
        const double t = now();
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        const bool ok = waitMsg(pipe, GST_MESSAGE_EOS, 90, "render");
        g_print("RESULT render ok=%d frames=%d ms=%.0f\n", ok, k.frames.load(), now() - t);
        gst_element_set_state(pipe, GST_STATE_NULL); gst_object_unref(pipe);
        fclose(k.raw); fclose(k.pts);
        if (!ok) return 1;
    }
    if (cl.isSet("frames")) {       // the same frames by seeking in PAUSED
        Rig r(p, id, false, QString(), true);
        if (!r.pause()) return 1;
        FILE *f = fopen(qPrintable(out + "/seek.raw"), "w");
        for (const QString &s : cl.value("frames").split(','))
            if (!r.seek(s.toULongLong() * frame) || !r.grab(f)) return 1;
        fclose(f);
        g_print("RESULT frames ok\n");
    }
    if (cl.isSet("seeks")) {
        Rig r(p, id, false, QString(), false);
        if (!r.pause()) return 1;
        const GstClockTime dur = ges_timeline_get_duration(r.tl);
        GRand *g = g_rand_new_with_seed(7);
        QVector<double> ms;
        for (int i = 0; i < cl.value("seeks").toInt(); ++i) {
            const GstClockTime t = GstClockTime(g_rand_double_range(g, 0, dur / frame - 1)) * frame;
            const double t0 = now();
            if (!r.seek(t)) { g_print("RESULT seek %d to frame %d failed\n", i, int(t / frame)); if (g_getenv("NESTED_HANG")) g_usleep(40000000); return 1; }
            ms << now() - t0;
        }
        g_rand_free(g);
        std::sort(ms.begin(), ms.end());
        g_print("RESULT seeks n=%d median=%.0f p90=%.0f max=%.0f\n", int(ms.size()), ms[ms.size() / 2], ms[ms.size() * 9 / 10], ms.last());
    }
    if (cl.isSet("play")) {         // real time
        const double sec = cl.value("play").toDouble();
        Rig r(p, id, true, QString(), false);
        if (!r.pause()) return 1;
        gst_element_set_state(r.pipe, GST_STATE_PLAYING);
        g_usleep(sec * 1e6);
        gint64 pos = 0; gst_element_query_position(r.pipe, GST_FORMAT_TIME, &pos);
        g_print("RESULT play frames=%d expected=%.0f maxGap=%.0f rssMB=%ld\n", r.v.frames.load(), pos / double(frame), r.v.maxGap.load(), rssKb() / 1024);
    }
    if (cl.isSet("cycles")) {       // lifetime: build, pause, seek, play a little, seek while playing, destroy
        long first = 0;
        const int n = cl.value("cycles").toInt();
        for (int i = 0; i < n; ++i) {
            {
                Rig r(p, id, true, QString(), false);
                if (!r.pause()) return 1;
                if (!r.seek(ges_timeline_get_duration(r.tl) * (i % 7) / 8)) return 1;
                gst_element_set_state(r.pipe, GST_STATE_PLAYING);
                g_usleep(60000);
                if (i % 2) { gst_element_seek_simple(r.pipe, GST_FORMAT_TIME, GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE), frame * 30); }
            }
            if (i == n / 4) first = rssKb();
        }
        g_print("RESULT cycles n=%d growMB=%.1f\n", n, (rssKb() - first) / 1024.0);
    }
    if (cl.isSet("edit")) {         // edits of the inner timeline inside the running outer one
        const QStringList a = cl.value("edit").split(':');   // nested clip id : inner clip id : at frame
        Rig r(p, id, false, QString(), true);
        if (!r.pause() || !r.seek(a[2].toULongLong() * frame)) return 1;
        FILE *f = fopen(qPrintable(out + "/edit.raw"), "w");
        r.grab(f);
        GESClip *nc = findClip(r.tl, qPrintable(a[0]));
        GESTimeline *in = nc ? gcs_nested_clip_inner(nc, GES_TRACK_TYPE_VIDEO) : nullptr;
        GESClip *ic = in ? findClip(in, qPrintable(a[1])) : nullptr;
        if (!ic) { g_print("RESULT edit: clip not found\n"); return 1; }
        // 1. a live property of an inner clip, no commit
        GESTrackElement *te = ges_clip_find_track_element(ic, nullptr, GES_TYPE_VIDEO_SOURCE);
        ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(te), "alpha", 0.5, nullptr);
        double t = now();
        bool ok = r.seek(a[2].toULongLong() * frame); r.grab(f);
        g_print("RESULT edit property ok=%d ms=%.0f\n", ok, now() - t);
        ges_timeline_element_set_child_properties(GES_TIMELINE_ELEMENT(te), "alpha", 1.0, nullptr);
        gst_object_unref(te);
        // 2. structure. replace: a new nested clip (new inner timeline) in the place of the
        // old one, one outer commit. inner / inner+outer: commits of the live inner timeline.
        const QString how = a.value(3, "replace");
        GstBus *bus = gst_element_get_bus(r.pipe);
        while (GstMessage *m = gst_bus_pop_filtered(bus, GST_MESSAGE_ASYNC_DONE)) gst_message_unref(m);
        gst_object_unref(bus);
        t = now();
        if (how == "replace") {
            QJsonObject tl2 = p.timelines["in"], st = tl2["state"].toObject();
            QJsonArray keep;
            for (const QJsonValue &v : st["clips"].toArray()) if (v.toObject()["clipId"].toString() != a[1]) keep << v;
            st["clips"] = keep; tl2["state"] = st; p.timelines["in"] = tl2;
            GESLayer *l = ges_clip_get_layer(nc);
            const auto st0 = ges_timeline_element_get_start(GES_TIMELINE_ELEMENT(nc)), d0 = ges_timeline_element_get_duration(GES_TIMELINE_ELEMENT(nc));
            ges_layer_remove_clip(l, nc);
            GESClip *n2 = nestedClip(p, "in", GES_TRACK_TYPE_VIDEO);
            g_object_set(n2, "start", st0, "duration", d0, nullptr);
            ges_layer_add_clip(l, n2);
            gst_object_unref(l);
            ges_timeline_commit(r.tl);
        } else {
            GESLayer *l = ges_clip_get_layer(ic);
            ges_layer_remove_clip(l, ic); gst_object_unref(l);
            ges_timeline_commit(in);
            if (how == "inner+outer") ges_timeline_commit(r.tl);
        }
        ok = waitMsg(r.pipe, GST_MESSAGE_ASYNC_DONE, 5, "commit");
        g_print("RESULT edit %s commit ok=%d ms=%.0f\n", qPrintable(how), ok, now() - t);
        ok = r.seek(a[2].toULongLong() * frame); r.grab(f);
        g_print("RESULT edit structure ok=%d ms=%.0f\n", ok, now() - t);
        // 3. playing on after it
        gst_element_set_state(r.pipe, GST_STATE_PLAYING);
        ok = waitMsg(r.pipe, GST_MESSAGE_EOS, 30, "eos after edit");
        g_print("RESULT edit playson ok=%d frames=%d\n", ok, r.v.frames.load());
        fclose(f);
    }
    if (g_getenv("NESTED_DEINIT")) { ges_deinit(); gst_deinit(); }     // leaks tracer
    return 0;
}
