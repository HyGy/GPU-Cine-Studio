/* GPU Cine Studio - SMPTE wipe transition GL filter element "gccwipe" */
#ifndef __GST_GL_WIPE_H__
#define __GST_GL_WIPE_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_WIPE (gst_gl_wipe_get_type())
G_DECLARE_FINAL_TYPE (GstGLWipe, gst_gl_wipe, GST, GL_WIPE, GstGLFilter)

/* Registers the "gccwipe" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_wipe_register (void);

G_END_DECLS

#endif
