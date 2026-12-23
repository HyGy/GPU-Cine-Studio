/* PROTOTYPE (timeline in timeline): a GES clip whose source is another
 * GESTimeline, built by the application. See plan_nested_timelines.md. */
#pragma once
#include <ges/ges.h>
G_BEGIN_DECLS
typedef struct {
  /* Returns a new (floating) timeline with ONE track of `type`. */
  GESTimeline *(*build) (GESTrackType type, gpointer user);
  gpointer user;
  GDestroyNotify free_user;
  gint width, height;           /* canvas of the inner timeline */
} GcsNestedSpec;

GType gcs_nested_clip_get_type (void);
/* Floating clip; takes the spec's ownership (g_new). Add with ges_layer_add_clip(). */
GESClip *gcs_nested_clip_new (GcsNestedSpec * spec, GESTrackType types);
/* The live inner timeline of the clip's track element, NULL before it was made. No ref. */
GESTimeline *gcs_nested_clip_inner (GESClip * clip, GESTrackType type);
/* Knobs for the measurements */
extern guint64 gcs_nested_queue_ns;     /* gessrc's queue; 0 = upstream's 2 s */
extern gint gcs_nested_unpremultiply;   /* GL: divide rgb by alpha after the inner mixer */
extern gint gcs_nested_use_bridge;      /* 1: own pipeline (nested_bridge.c), 0: gessrc */
G_END_DECLS
