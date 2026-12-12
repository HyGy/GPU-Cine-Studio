/* GPU Cine Studio - GPU port of GStreamer's "videobalance" as GL filter "gccbalance" */
#ifndef __GST_GL_BALANCE_H__
#define __GST_GL_BALANCE_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GCC_BALANCE (gst_gl_gcc_balance_get_type())
G_DECLARE_FINAL_TYPE (GstGLGccBalance, gst_gl_gcc_balance, GST, GL_GCC_BALANCE,
    GstGLFilter)

/* Registers the "gccbalance" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_balance_register (void);

G_END_DECLS

#endif
