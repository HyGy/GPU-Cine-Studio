/* GPU Cine Studio - GPU port of GStreamer's "gamma" as GL filter "gccgamma" */
#ifndef __GST_GL_GAMMA_H__
#define __GST_GL_GAMMA_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GCC_GAMMA (gst_gl_gcc_gamma_get_type())
G_DECLARE_FINAL_TYPE (GstGLGccGamma, gst_gl_gcc_gamma, GST, GL_GCC_GAMMA,
    GstGLFilter)

/* Registers the "gccgamma" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_gamma_register (void);

G_END_DECLS

#endif
