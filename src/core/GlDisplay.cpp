#include "GlDisplay.h"
#include <gst/gl/gl.h>
#include <string.h>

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
