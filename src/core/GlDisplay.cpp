#include "GlDisplay.h"
#include <gst/gl/gl.h>
#include <string.h>
#include <QSet>
#include <atomic>

GstContext *GlDisplay::fromSinkMessage(GstMessage *message)
{
    if (GST_MESSAGE_TYPE(message) != GST_MESSAGE_HAVE_CONTEXT || !GST_IS_ELEMENT(GST_MESSAGE_SRC(message))) return nullptr;
    GstElementFactory *factory = gst_element_get_factory(GST_ELEMENT(GST_MESSAGE_SRC(message)));
    if (!factory || strcmp(GST_OBJECT_NAME(factory), "qml6glsink") != 0) return nullptr;
    GstContext *context = nullptr;
    gst_message_parse_have_context(message, &context);
    if (context && !gst_context_has_context_type(context, GST_GL_DISPLAY_CONTEXT_TYPE)) {
        gst_context_unref(context);
        context = nullptr;
    }
    return context;
}

void GlDisplay::giveOwn(GstElement *pipeline)
{
    GstGLDisplay *display = gst_gl_display_new();
    if (!display) return;
    GstContext *context = gst_context_new(GST_GL_DISPLAY_CONTEXT_TYPE, TRUE);
    gst_context_set_gl_display(context, display);
    gst_element_set_context(pipeline, context);
    gst_context_unref(context);
    gst_object_unref(display);
}

// The GL context of a qml6glsink that is READY or further, or null. Owned by the caller.
static GstGLContext *contextOf(GstPad *sinkPad)
{
    GstGLContext *gl = nullptr;
    GstQuery *query = gst_query_new_context("gst.gl.local_context");
    if (gst_pad_query(sinkPad, query)) {
        GstContext *context = nullptr;
        gst_query_parse_context(query, &context);
        if (context) gst_structure_get(gst_context_get_structure(context), "context", GST_TYPE_GL_CONTEXT, &gl, nullptr);
    }
    gst_query_unref(query);
    return gl;
}

static void takeOut(GstGLContext *gl, bool putFirst)
{
    GstGLDisplay *display = gst_gl_context_get_display(gl);
    GST_OBJECT_LOCK(display);
    gst_gl_display_remove_context(display, gl);
    if (putFirst) gst_gl_display_add_context(display, gl);
    GST_OBJECT_UNLOCK(display);
    gst_object_unref(display);
}

void GlDisplay::prefer(GstElement *sink)
{
    GstPad *pad = sink ? gst_element_get_static_pad(sink, "sink") : nullptr;
    if (!pad) return;
    if (GstGLContext *gl = contextOf(pad)) {
        GstGLDisplay *display = gst_gl_context_get_display(gl);
        GST_OBJECT_LOCK(display);
        GstGLContext *first = gst_gl_display_get_gl_context_for_thread(display, nullptr);
        GST_OBJECT_UNLOCK(display);
        if (first != gl) takeOut(gl, true);
        gst_clear_object(&first);
        gst_object_unref(display);
        gst_object_unref(gl);
    }
    gst_object_unref(pad);
}

void GlDisplay::keepPrivate(GstElement *sink)
{
    GstPad *pad = sink ? gst_element_get_static_pad(sink, "sink") : nullptr;
    if (!pad) return;
    // The first question or event that reaches the sink: it has started by then.
    gst_pad_add_probe(pad, GstPadProbeType(GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_PUSH),
        [](GstPad *p, GstPadProbeInfo *info, gpointer data) -> GstPadProbeReturn {
            auto *busy = static_cast<std::atomic<bool> *>(data);
            if ((info->type & GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM) && GST_QUERY_TYPE(GST_PAD_PROBE_INFO_QUERY(info)) == GST_QUERY_CONTEXT)
                return GST_PAD_PROBE_OK;
            if (busy->exchange(true)) return GST_PAD_PROBE_OK;
            GstGLContext *gl = contextOf(p);
            if (!gl) {
                busy->store(false);
                return GST_PAD_PROBE_OK;
            }
            takeOut(gl, false);
            gst_object_unref(gl);
            return GST_PAD_PROBE_REMOVE;
        }, new std::atomic<bool>(false), [](gpointer d) { delete static_cast<std::atomic<bool> *>(d); });
    gst_object_unref(pad);
}

int GlDisplay::contextsIn(GstElement *pipeline)
{
    QSet<gpointer> found;
    GstIterator *it = gst_bin_iterate_recurse(GST_BIN(pipeline));
    gst_iterator_foreach(it, [](const GValue *v, gpointer data) {
        auto *e = static_cast<GObject *>(g_value_get_object(v));
        GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "context");
        if (!spec || !g_type_is_a(spec->value_type, GST_TYPE_GL_CONTEXT)) return;
        GstGLContext *gl = nullptr;
        g_object_get(e, "context", &gl, nullptr);
        if (!gl) return;
        static_cast<QSet<gpointer> *>(data)->insert(gl);
        gst_object_unref(gl);
    }, &found);
    gst_iterator_free(it);
    return int(found.size());
}
