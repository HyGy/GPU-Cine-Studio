/* GPU Cine Studio - colour-grade node graph GL filter element "gccgradegraph" */
#ifndef __GST_GL_GRADE_GRAPH_H__
#define __GST_GL_GRADE_GRAPH_H__

#include <gst/gst.h>
#include <gst/gl/gstglfilter.h>

G_BEGIN_DECLS

#define GST_TYPE_GL_GRADE_GRAPH (gst_gl_grade_graph_get_type())
G_DECLARE_FINAL_TYPE (GstGLGradeGraph, gst_gl_grade_graph, GST, GL_GRADE_GRAPH,
    GstGLFilter)

/* Registers the "gccgradegraph" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_gl_grade_graph_register (void);

G_END_DECLS

#endif
