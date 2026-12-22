/* GPU Cine Studio - "gcsrgbtoyuv": RGBA canvas -> BT.709 YUV on the CPU,
 * correctly rounded (see gstcsrgbtoyuv.c) */
#ifndef __GST_CS_RGB_TO_YUV_H__
#define __GST_CS_RGB_TO_YUV_H__

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>

G_BEGIN_DECLS

#define GST_TYPE_CS_RGB_TO_YUV (gst_cs_rgb_to_yuv_get_type())
G_DECLARE_FINAL_TYPE (GstCsRgbToYuv, gst_cs_rgb_to_yuv, GST, CS_RGB_TO_YUV, GstVideoFilter)

/* Registers the element into the default GStreamer registry. Call once after
 * gst_init(). Returns TRUE on success. */
gboolean gst_cs_rgb_to_yuv_register (void);

G_END_DECLS

#endif
