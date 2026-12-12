/* GPU Cine Studio - GPU port of gdkpixbufoverlay as GL filter "gccoverlay" */
#ifndef __GST_GL_OVERLAY_H__
#define __GST_GL_OVERLAY_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GCC_OVERLAY (gst_gl_gcc_overlay_get_type())
G_DECLARE_FINAL_TYPE (GstGLGccOverlay, gst_gl_gcc_overlay, GST, GL_GCC_OVERLAY,
    GstGLFilter)

/* Registers the "gccoverlay" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_overlay_register (void);

G_END_DECLS

#endif
