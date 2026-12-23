/* GPU Cine Studio - premultiplied -> straight alpha as GL filter "gccunpremult" */
#ifndef __GST_GL_UNPREMULTIPLY_H__
#define __GST_GL_UNPREMULTIPLY_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GCC_UNPREMULT (gst_gl_gcc_unpremult_get_type())
G_DECLARE_FINAL_TYPE (GstGLGccUnpremult, gst_gl_gcc_unpremult, GST,
    GL_GCC_UNPREMULT, GstGLFilter)

/* Registers the "gccunpremult" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_unpremultiply_register (void);

G_END_DECLS

#endif
