/* PROTOTYPE: plays a GESTimeline (one track) in its OWN pipeline and hands its
 * buffers to the element graph it is in. To the outer composition it is an
 * ordinary seekable live-less source, no composition inside a composition. */
#pragma once
#include <ges/ges.h>
G_BEGIN_DECLS
/* Floating element. `timeline` is floating or owned by nobody: taken. */
GstElement *gcs_nested_bridge_new (GESTimeline * timeline, gboolean video, gboolean gl, GstClockTime duration);
extern gint gcs_nested_bridge_buffers;  /* read-ahead (default 3) */
G_END_DECLS
