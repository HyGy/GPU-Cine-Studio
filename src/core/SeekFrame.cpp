#include "SeekFrame.h"

namespace {

struct First {                                      // (all on the pad's streaming thread)
    bool next = false;                              // the next buffer is the first of its segment
    GstClockTime start = 0, frame = 0;              // of the segment; how long one picture lasts, 0 = not known
    bool speed = false;                             // the videorate of a clip's speed (perhaps)
};

GstPadProbeReturn probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    auto *f = static_cast<First *>(data);
    if (info->type & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *e = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(e) == GST_EVENT_CAPS) {
            GstCaps *caps = nullptr;
            gst_event_parse_caps(e, &caps);
            int n = 0, d = 0;
            const GstStructure *s = caps && !gst_caps_is_empty(caps) ? gst_caps_get_structure(caps, 0) : nullptr;
            f->frame = s && gst_structure_get_fraction(s, "framerate", &n, &d) && n > 0 && d > 0 ? gst_util_uint64_scale_int(GST_SECOND, d, n) : 0;
        } else if (GST_EVENT_TYPE(e) == GST_EVENT_SEGMENT) {
            const GstSegment *s = nullptr;
            gst_event_parse_segment(e, &s);
            f->next = s->format == GST_FORMAT_TIME && s->rate > 0;
            f->start = s->start;
        }
        return GST_PAD_PROBE_OK;
    }
    if (!f->next) return GST_PAD_PROBE_OK;
    f->next = false;
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    if (f->speed) {
        gdouble rate = 1.0;
        GstElement *e = gst_pad_get_parent_element(pad);
        if (e) g_object_get(e, "rate", &rate, nullptr);
        gst_clear_object(&e);
        if (rate == 1.0) return GST_PAD_PROBE_OK;
    }
    const GstClockTime lasts = GST_BUFFER_DURATION(b);
    if (!f->frame || GST_BUFFER_PTS(b) != f->start || !GST_CLOCK_TIME_IS_VALID(lasts) || lasts >= f->frame) return GST_PAD_PROBE_OK;
    const GstClockTime cut = f->frame - lasts;
    if (cut > f->start) return GST_PAD_PROBE_OK;
    b = gst_buffer_make_writable(b);
    GST_BUFFER_PTS(b) -= cut;
    GST_BUFFER_DURATION(b) = f->frame;
    GST_PAD_PROBE_INFO_DATA(info) = b;
    return GST_PAD_PROBE_OK;
}

// Behind the first videorate: what begins before the segment is cut to it.
GstPadProbeReturn cutProbe(GstPad *, GstPadProbeInfo *info, gpointer data)
{
    auto *f = static_cast<First *>(data);
    if (info->type & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *e = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(e) == GST_EVENT_SEGMENT) {
            const GstSegment *s = nullptr;
            gst_event_parse_segment(e, &s);
            f->next = s->format == GST_FORMAT_TIME && s->rate > 0;
            f->start = s->start;
        }
        return GST_PAD_PROBE_OK;
    }
    if (!f->next) return GST_PAD_PROBE_OK;
    f->next = false;
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    const GstClockTime at = GST_BUFFER_PTS(b), lasts = GST_BUFFER_DURATION(b);
    if (!GST_CLOCK_TIME_IS_VALID(at) || !GST_CLOCK_TIME_IS_VALID(lasts) || at >= f->start || at + lasts <= f->start) return GST_PAD_PROBE_OK;
    b = gst_buffer_make_writable(b);
    GST_BUFFER_PTS(b) = f->start;
    GST_BUFFER_DURATION(b) = at + lasts - f->start;
    GST_PAD_PROBE_INFO_DATA(info) = b;
    return GST_PAD_PROBE_OK;
}

void watch(GstElement *e, const char *padName, GstPadProbeCallback callback, bool speed)
{
    GstPad *pad = gst_element_get_static_pad(e, padName);
    if (!pad) return;
    auto *f = new First;
    f->speed = speed;
    gst_pad_add_probe(pad, GstPadProbeType(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM), callback, f,
                      [](gpointer p) { delete static_cast<First *>(p); });
    gst_object_unref(pad);
}

// The one GES puts into every video source (ges-video-source.c).
bool isSourceRate(GstElement *e)
{
    gchar *name = gst_element_get_name(e);
    const bool is = g_str_has_prefix(name, "ges") && g_str_has_suffix(name, "-rate");
    g_free(name);
    return is;
}

void onElement(GstBin *, GstBin *, GstElement *e, gpointer)
{
    GstElementFactory *factory = gst_element_get_factory(e);
    if (!factory || g_strcmp0(GST_OBJECT_NAME(factory), "videorate") != 0) return;
    const bool source = isSourceRate(e);
    watch(e, "sink", probe, !source);
    if (source) watch(e, "src", cutProbe, false);
}
}

void SeekFrame::keepPictures(GstElement *source)
{
    if (!source || !GST_IS_BIN(source)) return;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(source));
    gst_iterator_foreach(it, [](const GValue *v, gpointer) {
        auto *e = static_cast<GstElement *>(g_value_get_object(v));
        if (isSourceRate(e)) g_object_set(e, "skip-to-first", TRUE, nullptr);
    }, nullptr);
    gst_iterator_free(it);
}

void SeekFrame::install(GstElement *timeline)
{
    g_signal_connect(timeline, "deep-element-added", G_CALLBACK(onElement), nullptr);
}
