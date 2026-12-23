#include "nested_bridge.h"
#include <gst/app/gstappsink.h>
#include <gst/base/gstpushsrc.h>
#include <gst/gl/gl.h>

gint gcs_nested_bridge_buffers = 3;

typedef struct {
  GstPushSrc parent;
  GstElement *pipe, *sink;
  GstClockTime duration;
  GstCaps *caps;
  gint flushing;                /* atomic: unlock() */
  guint64 last_rt;              /* inner running time of the last buffer; object lock */
  gint past_end;                /* atomic */
  gint seek_seq;                /* atomic: seqnum of the seek whose flush has not come yet */
  gboolean gl, video, prerolled;
  GstGLDisplay *display; GstGLContext *other;   /* as handed down by the outer bins */
} GcsNestedBridge;
typedef struct { GstPushSrcClass parent; } GcsNestedBridgeClass;
G_DEFINE_TYPE (GcsNestedBridge, gcs_nested_bridge, GST_TYPE_PUSH_SRC)

static GstStaticPadTemplate tmpl = GST_STATIC_PAD_TEMPLATE ("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

/* Device contexts (CUDA, VA display) an inner pipeline makes are kept for the
 * whole process and given to every later one: a CUDA context costs ~130 MB of
 * VRAM and the driver does not give all of it back when it is destroyed. */
static GMutex shared_lock;
static GHashTable *shared;      /* context type -> GstContext */

static GstContext *
shared_get (const gchar * type)
{
  g_mutex_lock (&shared_lock);
  GstContext *c = shared ? g_hash_table_lookup (shared, type) : NULL;
  if (c) gst_context_ref (c);
  g_mutex_unlock (&shared_lock);
  return c;
}

static void
shared_put (GstContext * c)
{
  const gchar *type = gst_context_get_context_type (c);
  if (!gst_context_is_persistent (c) || g_str_has_prefix (type, "gst.gl.")) return;
  g_mutex_lock (&shared_lock);
  if (!shared) shared = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) gst_context_unref);
  if (!g_hash_table_contains (shared, type)) g_hash_table_insert (shared, g_strdup (type), gst_context_ref (c));
  g_mutex_unlock (&shared_lock);
}

/* The inner pipeline's elements ask on ITS bus for the GL display / context:
 * they get the ones of the outer pipeline. */
static GstBusSyncReply
on_sync (GstBus * bus, GstMessage * m, gpointer u)
{
  GcsNestedBridge *b = u;
  if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_NEED_CONTEXT) {
    const gchar *type;
    gst_message_parse_context_type (m, &type);
    GstContext *c = gst_element_get_context (GST_ELEMENT (b), type);
    if (!c) c = shared_get (type);
    if (c) {
      gst_element_set_context (GST_ELEMENT (GST_MESSAGE_SRC (m)), c);
      gst_context_unref (c);
    }
  } else if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_HAVE_CONTEXT) {
    GstContext *c = NULL;
    gst_message_parse_have_context (m, &c);
    if (c) { shared_put (c); gst_context_unref (c); }
  } else if (GST_MESSAGE_TYPE (m) == GST_MESSAGE_ERROR) {
    GError *e; gchar *d;
    gst_message_parse_error (m, &e, &d);
    GST_ELEMENT_ERROR (b, STREAM, FAILED, ("nested timeline: %s", e->message), ("%s", d));
    g_error_free (e); g_free (d);
  }
  gst_message_unref (m);
  return GST_BUS_DROP;
}

/* A composition carries a seek out later, on its own thread: until its flush
 * passes the sink, the sink still hands out buffers of the old place. */
static GstPadProbeReturn
on_flush (GstPad * p, GstPadProbeInfo * info, gpointer u)
{
  GcsNestedBridge *b = u;
  GstEvent *e = GST_PAD_PROBE_INFO_EVENT (info);
  if (GST_EVENT_TYPE (e) == GST_EVENT_FLUSH_STOP && (gint) gst_event_get_seqnum (e) == g_atomic_int_get (&b->seek_seq))
    g_atomic_int_set (&b->seek_seq, 0);
  return GST_PAD_PROBE_OK;
}

/* Bins hand their contexts to what is added to them; asking with a message
 * instead does not work, a composition drops its children's messages while
 * it changes its stack. */
static void
br_set_context (GstElement * e, GstContext * c)
{
  GcsNestedBridge *b = (GcsNestedBridge *) e;
  if (b->gl) gst_gl_handle_set_context (e, c, &b->display, &b->other);
  GST_ELEMENT_CLASS (gcs_nested_bridge_parent_class)->set_context (e, c);
}

static gboolean
br_start (GstBaseSrc * s)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  if (b->gl) {
    gst_gl_ensure_element_data (GST_ELEMENT (b), &b->display, &b->other);
    if (g_getenv ("NESTED_DEBUG")) g_printerr ("bridge display %p other %p\n", b->display, b->other);
    if (b->display) {
      GstContext *c = gst_context_new (GST_GL_DISPLAY_CONTEXT_TYPE, TRUE);
      gst_context_set_gl_display (c, b->display);
      gst_element_set_context (b->pipe, c);
      gst_context_unref (c);
    }
    if (b->other) {
      GstContext *c = gst_context_new ("gst.gl.app_context", TRUE);
      gst_structure_set (gst_context_writable_structure (c), "context", GST_TYPE_GL_CONTEXT, b->other, NULL);
      gst_element_set_context (b->pipe, c);
      gst_context_unref (c);
    }
  }
  g_atomic_int_set (&b->flushing, 0);
  b->prerolled = FALSE;
  b->last_rt = GST_CLOCK_TIME_NONE;
  g_atomic_int_set (&b->past_end, 0);
  g_atomic_int_set (&b->seek_seq, 0);
  return gst_element_set_state (b->pipe, GST_STATE_PAUSED) != GST_STATE_CHANGE_FAILURE;
}

static gboolean
br_stop (GstBaseSrc * s)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  if (g_getenv ("NESTED_DEBUG")) g_printerr ("bridge stop\n");
  gst_element_set_state (b->pipe, GST_STATE_NULL);
  gst_clear_caps (&b->caps);
  return TRUE;
}

static gboolean br_unlock (GstBaseSrc * s) { g_atomic_int_set (&((GcsNestedBridge *) s)->flushing, 1); return TRUE; }
static gboolean br_unlock_stop (GstBaseSrc * s) { g_atomic_int_set (&((GcsNestedBridge *) s)->flushing, 0); return TRUE; }
static gboolean br_seekable (GstBaseSrc * s) { return TRUE; }
static gboolean br_size (GstBaseSrc * s, guint64 * d) { return FALSE; }

static gboolean
br_do_seek (GstBaseSrc * s, GstSegment * seg)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  if (g_getenv ("NESTED_DEBUG")) g_printerr ("bridge seek %" GST_TIME_FORMAT " prerolled %d flags %d\n", GST_TIME_ARGS (seg->start), b->prerolled, seg->flags);
  /* Only a prerolled pipeline takes a seek. The first one is the initial
   * segment (0..): nothing to do for it. */
  if (!b->prerolled) {
    if (gst_element_get_state (b->pipe, NULL, NULL, 10 * GST_SECOND) != GST_STATE_CHANGE_SUCCESS)
      return FALSE;
    b->prerolled = TRUE;
    gst_element_set_state (b->pipe, GST_STATE_PLAYING);
    if (seg->start == 0) return TRUE;
  }
  if (seg->start >= b->duration) { g_atomic_int_set (&b->past_end, 1); return TRUE; }   /* nothing there: create() says EOS */
  g_atomic_int_set (&b->past_end, 0);
  GstEvent *ev = gst_event_new_seek (1.0, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE,
      GST_SEEK_TYPE_SET, seg->start, GST_SEEK_TYPE_SET, b->duration);
  g_atomic_int_set (&b->seek_seq, (gint) gst_event_get_seqnum (ev));
  return gst_element_send_event (b->pipe, ev);
}

static GstFlowReturn
br_create (GstPushSrc * s, GstBuffer ** out)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  GstSample *smp = NULL;
  while (!smp) {
    if (g_atomic_int_get (&b->flushing)) return GST_FLOW_FLUSHING;
    if (g_atomic_int_get (&b->past_end)) return GST_FLOW_EOS;
    if (g_atomic_int_get (&b->seek_seq)) { g_usleep (1000); continue; }
    smp = gst_app_sink_try_pull_sample (GST_APP_SINK (b->sink), 20 * GST_MSECOND);
    if (!smp && gst_app_sink_is_eos (GST_APP_SINK (b->sink))) return GST_FLOW_EOS;
  }
  GstCaps *caps = gst_sample_get_caps (smp);
  if (!b->caps || !gst_caps_is_equal (caps, b->caps)) {
    gst_caps_replace (&b->caps, caps);
    gst_base_src_set_caps (GST_BASE_SRC (s), caps);
  }
  GstBuffer *buf = gst_buffer_copy (gst_sample_get_buffer (smp));
  GST_BUFFER_PTS (buf) = gst_segment_to_stream_time (gst_sample_get_segment (smp), GST_FORMAT_TIME, GST_BUFFER_PTS (buf));
  GST_BUFFER_DTS (buf) = GST_CLOCK_TIME_NONE;
  if (g_getenv ("NESTED_DEBUG") && b->video) g_printerr ("bridge out %" GST_TIME_FORMAT "\n", GST_TIME_ARGS (GST_BUFFER_PTS (buf)));
  GST_OBJECT_LOCK (b);
  b->last_rt = gst_segment_to_running_time (gst_sample_get_segment (smp), GST_FORMAT_TIME, GST_BUFFER_PTS (gst_sample_get_buffer (smp)));
  GST_OBJECT_UNLOCK (b);
  gst_sample_unref (smp);
  *out = buf;
  return GST_FLOW_OK;
}

/* A late sink tells upstream, so that mixer and decoders skip frames. Swallowed
 * here, the inner timeline would render every late frame in full. The time in
 * the event is the outer one: replaced by the inner time of the last buffer. */
static gboolean
br_event (GstBaseSrc * s, GstEvent * e)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  if (GST_EVENT_TYPE (e) == GST_EVENT_QOS) {
    GstQOSType type; gdouble prop; GstClockTimeDiff diff; GstClockTime rt;
    gst_event_parse_qos (e, &type, &prop, &diff, NULL);
    GST_OBJECT_LOCK (b); rt = b->last_rt; GST_OBJECT_UNLOCK (b);
    if (GST_CLOCK_TIME_IS_VALID (rt) && !g_atomic_int_get (&b->seek_seq) && (diff >= 0 || rt > (GstClockTime) - diff)) {
      GstPad *p = gst_element_get_static_pad (b->sink, "sink");
      gst_pad_push_event (p, gst_event_new_qos (type, prop, diff, rt));
      gst_object_unref (p);
    }
    return TRUE;
  }
  return GST_BASE_SRC_CLASS (gcs_nested_bridge_parent_class)->event (s, e);
}

static gboolean
br_query (GstBaseSrc * s, GstQuery * q)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  if (GST_QUERY_TYPE (q) == GST_QUERY_DURATION) {
    GstFormat f; gst_query_parse_duration (q, &f, NULL);
    if (f == GST_FORMAT_TIME) { gst_query_set_duration (q, f, b->duration); return TRUE; }
  }
  return GST_BASE_SRC_CLASS (gcs_nested_bridge_parent_class)->query (s, q);
}

static GstCaps *br_caps (GstBaseSrc * s, GstCaps * filter)
{
  GcsNestedBridge *b = (GcsNestedBridge *) s;
  return b->caps ? gst_caps_ref (b->caps) : gst_caps_new_any ();
}
static gboolean br_negotiate (GstBaseSrc * s) { return TRUE; }      /* caps come with the first buffer */
static gboolean br_alloc (GstBaseSrc * s, GstQuery * q) { return TRUE; }

static void
br_finalize (GObject * o)
{
  GcsNestedBridge *b = (GcsNestedBridge *) o;
  if (g_getenv ("NESTED_DEBUG")) g_printerr ("bridge finalize\n");
  gst_element_set_state (b->pipe, GST_STATE_NULL);
  gst_object_unref (b->sink);
  gst_object_unref (b->pipe);
  gst_clear_caps (&b->caps);
  gst_clear_object (&b->display);
  gst_clear_object (&b->other);
  G_OBJECT_CLASS (gcs_nested_bridge_parent_class)->finalize (o);
}

static void
gcs_nested_bridge_class_init (GcsNestedBridgeClass * k)
{
  GstBaseSrcClass *bk = GST_BASE_SRC_CLASS (k);
  G_OBJECT_CLASS (k)->finalize = br_finalize;
  GST_ELEMENT_CLASS (k)->set_context = br_set_context;
  gst_element_class_add_static_pad_template (GST_ELEMENT_CLASS (k), &tmpl);
  gst_element_class_set_static_metadata (GST_ELEMENT_CLASS (k), "Nested timeline", "Source", "Buffers of another timeline", "GPU Cine Studio");
  bk->start = br_start; bk->stop = br_stop; bk->unlock = br_unlock; bk->unlock_stop = br_unlock_stop;
  bk->is_seekable = br_seekable; bk->do_seek = br_do_seek; bk->query = br_query; bk->event = br_event; bk->get_size = br_size;
  bk->get_caps = br_caps; bk->negotiate = br_negotiate; bk->decide_allocation = br_alloc;
  GST_PUSH_SRC_CLASS (k)->create = br_create;
}
static void gcs_nested_bridge_init (GcsNestedBridge * b)
{
  gst_base_src_set_format (GST_BASE_SRC (b), GST_FORMAT_TIME);
  gst_base_src_set_live (GST_BASE_SRC (b), FALSE);
}

GstElement *
gcs_nested_bridge_new (GESTimeline * tl, gboolean video, gboolean gl, GstClockTime duration)
{
  GcsNestedBridge *b = g_object_new (gcs_nested_bridge_get_type (), NULL);
  b->gl = gl && video; b->video = video; b->duration = duration;
  /* A plain pipeline: GESPipeline may only change state on the thread that
   * made it, and here the outer composition's thread does that. */
  GstElement *p = gst_pipeline_new (NULL), *q = gst_element_factory_make ("queue", NULL);
  b->pipe = gst_object_ref_sink (p);
  b->sink = gst_object_ref_sink (gst_element_factory_make ("appsink", NULL));
  g_object_set (q, "max-size-buffers", video ? gcs_nested_bridge_buffers : 0, "max-size-bytes", 0,
      "max-size-time", video ? (guint64) 0 : 200 * GST_MSECOND, NULL);
  g_object_set (b->sink, "sync", FALSE, "max-buffers", 1, "enable-last-sample", FALSE, "qos", FALSE, NULL);
  gst_bin_add_many (GST_BIN (p), GST_ELEMENT (tl), q, b->sink, NULL);
  GList *tracks = ges_timeline_get_tracks (tl);
  GstPad *tp = ges_timeline_get_pad_for_track (tl, tracks->data), *qs = gst_element_get_static_pad (q, "sink");
  if (gst_pad_link (tp, qs) != GST_PAD_LINK_OK) g_printerr ("nested: timeline not linked\n");
  gst_object_unref (tp); gst_object_unref (qs);
  g_list_free_full (tracks, gst_object_unref);
  gst_element_link (q, b->sink);
  GstPad *sp = gst_element_get_static_pad (b->sink, "sink");
  gst_pad_add_probe (sp, GST_PAD_PROBE_TYPE_EVENT_FLUSH, on_flush, b, NULL);
  gst_object_unref (sp);
  gst_pipeline_use_clock (GST_PIPELINE (p), NULL);
  GstBus *bus = gst_pipeline_get_bus (GST_PIPELINE (p));
  gst_bus_set_sync_handler (bus, on_sync, b, NULL);
  gst_object_unref (bus);
  return GST_ELEMENT (b);
}
