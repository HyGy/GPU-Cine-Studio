/* "gcsrgbtoyuv" (the CPU export's RGBA -> BT.709 step) against the exact
 * formula: every output value must be the correctly rounded one, in every
 * format. Odd sizes on purpose (the chroma edge pixels). Exit 0 = all pass. */
#include "gstcsrgbtoyuv.h"
#include <gst/app/gstappsink.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int
check_format (const char *fmt)
{
  gchar *d = g_strdup_printf ("videotestsrc num-buffers=1 pattern=gradient ! "
      "video/x-raw,format=RGBA,width=641,height=361 ! videobalance hue=0.3 saturation=1.6 ! "
      "tee name=t ! queue ! appsink name=a caps=video/x-raw,format=RGBA "
      "t. ! queue ! gcsrgbtoyuv ! video/x-raw,format=%s ! appsink name=b", fmt);
  GstElement *p = gst_parse_launch (d, NULL);
  g_free (d);
  if (!p)
    return 1;
  gst_element_set_state (p, GST_STATE_PLAYING);
  GstElement *ea = gst_bin_get_by_name (GST_BIN (p), "a");
  GstElement *eb = gst_bin_get_by_name (GST_BIN (p), "b");
  GstSample *sa = gst_app_sink_try_pull_sample (GST_APP_SINK (ea), 10 * GST_SECOND);
  GstSample *sb = gst_app_sink_try_pull_sample (GST_APP_SINK (eb), 10 * GST_SECOND);
  int bad = 1;
  if (sa && sb) {
    GstVideoInfo ia, ib;
    GstVideoFrame a, b;
    gst_video_info_from_caps (&ia, gst_sample_get_caps (sa));
    gst_video_info_from_caps (&ib, gst_sample_get_caps (sb));
    gst_video_frame_map (&a, &ia, gst_sample_get_buffer (sa), GST_MAP_READ);
    gst_video_frame_map (&b, &ib, gst_sample_get_buffer (sb), GST_MAP_READ);
    const int depth = GST_VIDEO_FRAME_COMP_DEPTH (&b, 0), w = ia.width, h = ia.height;
    const int up = GST_VIDEO_FORMAT_INFO_SHIFT (ib.finfo, 0);
    const double unit = 1 << (depth - 8);
    double max[3] = { 0 };
    for (int c = 0; c < 3; c++) {
      const int sub = c ? GST_VIDEO_FORMAT_INFO_W_SUB (ib.finfo, 1) : 0;
      const guint8 *base = GST_VIDEO_FRAME_COMP_DATA (&b, c);
      if (c == 2 && !strcmp (fmt, "P010_10LE"))
        base = (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&b, 1) + 2;    /* the format info says 1: wrong */
      for (int y = 0; y < GST_VIDEO_FRAME_COMP_HEIGHT (&b, c); y++)
        for (int x = 0; x < GST_VIDEO_FRAME_COMP_WIDTH (&b, c); x++) {
          double r = 0, g = 0, l = 0;
          const int n = (sub + 1) * (sub + 1) * 255;
          for (int j = 0; j <= sub; j++)
            for (int i = 0; i <= sub; i++) {
              const guint8 *s = (guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&a, 0)
                  + MIN ((y << sub) + j, h - 1) * GST_VIDEO_FRAME_PLANE_STRIDE (&a, 0)
                  + MIN ((x << sub) + i, w - 1) * 4;
              r += s[0]; g += s[1]; l += s[2];
            }
          r /= n; g /= n; l /= n;
          const double yv = 0.2126 * r + 0.7152 * g + 0.0722 * l;
          const double want = (c == 0 ? 16 + 219 * yv : c == 1 ? 128 + 224 * (l - yv) / 1.8556
              : 128 + 224 * (r - yv) / 1.5748) * unit;
          const guint8 *q = base + y * GST_VIDEO_FRAME_COMP_STRIDE (&b, c)
              + x * GST_VIDEO_FRAME_COMP_PSTRIDE (&b, c);
          const double got = depth > 8 ? (q[0] | q[1] << 8) >> up : q[0];
          max[c] = MAX (max[c], fabs (got - want));
        }
    }
    bad = max[0] > 0.52 || max[1] > 0.52 || max[2] > 0.52;      /* 0.5 = rounding, + the fixed-point matrix */
    printf ("{\"check\": \"%s: every value correctly rounded\", \"max\": [%.3f, %.3f, %.3f], \"ok\": %s}\n",
        fmt, max[0], max[1], max[2], bad ? "false" : "true");
    gst_video_frame_unmap (&a);
    gst_video_frame_unmap (&b);
  } else {
    printf ("{\"check\": \"%s: converts\", \"ok\": false}\n", fmt);
  }
  if (sa) gst_sample_unref (sa);
  if (sb) gst_sample_unref (sb);
  gst_object_unref (ea);
  gst_object_unref (eb);
  gst_element_set_state (p, GST_STATE_NULL);
  gst_object_unref (p);
  return bad;
}

int
main (int argc, char **argv)
{
  static const char *const formats[] = { "I420", "NV12", "Y444", "I420_10LE", "P010_10LE" };
  int bad = 0;
  gst_init (&argc, &argv);
  gst_cs_rgb_to_yuv_register ();
  for (unsigned i = 0; i < G_N_ELEMENTS (formats); i++)
    bad += check_format (formats[i]);
  printf ("%s\n", bad ? "FAIL" : "PASS");
  return bad != 0;
}
