/* GPU Cine Studio - colour-grade corrector node CPU element "gcsgrade"
 * (the CPU twin of gccgrade, src/core/gl/gstglgrade.c) */
#ifndef __GST_CS_GRADE_H__
#define __GST_CS_GRADE_H__

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>

G_BEGIN_DECLS

#define GST_TYPE_CS_GRADE (gst_cs_grade_get_type())
G_DECLARE_FINAL_TYPE (GstCsGrade, gst_cs_grade, GST, CS_GRADE, GstVideoFilter)

/* Registers the "gcsgrade" element into the default GStreamer registry.
 * Call once after gst_init(). Returns TRUE on success. */
gboolean gst_cs_grade_register (void);

G_END_DECLS

#endif
