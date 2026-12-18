/* GPU Cine Studio - colour-grade corrector node GL filter element "gccgrade" */
#ifndef __GST_GL_GRADE_H__
#define __GST_GL_GRADE_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GRADE (gst_gl_grade_get_type())
G_DECLARE_FINAL_TYPE (GstGLGrade, gst_gl_grade, GST, GL_GRADE, GstGLFilter)

/* Registers the "gccgrade" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_grade_register (void);

G_END_DECLS

#endif
