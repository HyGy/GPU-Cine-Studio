/* GPU Cine Studio - colour-grade node graph CPU element "gcsgradegraph"
 * (the CPU twin of gccgradegraph, src/core/gl/gstglgradegraph.c) */
#ifndef __GST_CS_GRADE_GRAPH_H__
#define __GST_CS_GRADE_GRAPH_H__

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>

G_BEGIN_DECLS

#define GST_TYPE_CS_GRADE_GRAPH (gst_cs_grade_graph_get_type())
G_DECLARE_FINAL_TYPE (GstCsGradeGraph, gst_cs_grade_graph, GST, CS_GRADE_GRAPH,
    GstVideoFilter)

/* Registers the "gcsgradegraph" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_cs_grade_graph_register (void);

G_END_DECLS

#endif
