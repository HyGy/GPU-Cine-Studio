/* GPU Cine Studio: symbol prefix for the SMPTE wipe-mask code in this
 * directory.
 *
 * gstmask.c, gstmask.h, barboxwipes.c, paint.c and paint.h are copied
 * unchanged from GStreamer 1.28.8 gst-plugins-good/gst/smpte/ (see README.md
 * here); the only edit is one #include of this header in gstmask.h and
 * paint.h. It renames the external symbols so that linking these files into
 * the application can never clash with, or interpose, the copies inside
 * GStreamer's own libgstsmpte.so. */
#ifndef __GCC_WIPEMASK_NS_H__
#define __GCC_WIPEMASK_NS_H__

#define _gst_mask_init                  gcc_wipemask_init
#define _gst_mask_register              gcc_wipemask_register
#define _gst_mask_default_destroy       gcc_wipemask_default_destroy
#define gst_mask_get_definitions        gcc_wipemask_get_definitions
#define gst_mask_factory_new            gcc_wipemask_factory_new
#define gst_mask_destroy                gcc_wipemask_destroy
#define _gst_barboxwipes_register       gcc_wipemask_barboxwipes_register
#define gst_smpte_paint_vbox            gcc_wipemask_paint_vbox
#define gst_smpte_paint_hbox            gcc_wipemask_paint_hbox
#define gst_smpte_paint_triangle_linear gcc_wipemask_paint_triangle_linear
#define gst_smpte_paint_triangle_clock  gcc_wipemask_paint_triangle_clock
#define gst_smpte_paint_box_clock       gcc_wipemask_paint_box_clock

#endif
