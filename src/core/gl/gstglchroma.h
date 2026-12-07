/* GPU Cine Studio - chroma key GL filter element "gccchroma" */
#ifndef __GST_GL_CHROMA_H__
#define __GST_GL_CHROMA_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_CHROMA (gst_gl_chroma_get_type())
G_DECLARE_FINAL_TYPE (GstGLChroma, gst_gl_chroma, GST, GL_CHROMA, GstGLFilter)

/* Registers the "gccchroma" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_chroma_register (void);

G_END_DECLS

#endif
