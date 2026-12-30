/* See gstcut.h. */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include "gstcut.h"
#include <gst/base/gstbasetransform.h>
#include <gst/base/gstpushsrc.h>
#include <gst/video/video.h>
#include <ges/ges.h>
#include <ges/ges-frame-composition-meta.h>

GST_DEBUG_CATEGORY_STATIC (gcc_cut_debug);
#define GST_CAT_DEFAULT gcc_cut_debug

/* ------------------------------------------------------------------- meta */

typedef struct
{
  GstMeta meta;
  GstBuffer *cut;
} GccCutMeta;

static GType
gcc_cut_meta_api_get_type (void)
{
  static gsize type = 0;
  static const gchar *tags[] = { NULL };
  if (g_once_init_enter (&type)) {
    GType t = gst_meta_api_type_register ("GccCutMetaAPI", tags);
    g_once_init_leave (&type, t);
  }
  return (GType) type;
}

static gboolean
gcc_cut_meta_init (GstMeta * meta, gpointer params, GstBuffer * buffer)
{
  ((GccCutMeta *) meta)->cut = NULL;
  return TRUE;
}

static void
gcc_cut_meta_free (GstMeta * meta, GstBuffer * buffer)
{
  gst_clear_buffer (&((GccCutMeta *) meta)->cut);
}

static gboolean
gcc_cut_meta_transform (GstBuffer * dest, GstMeta * meta, GstBuffer * buffer,
    GQuark type, gpointer data)
{
  GccCutMeta *m = (GccCutMeta *) meta;
  if (GST_META_TRANSFORM_IS_COPY (type) && m->cut)
    gcc_buffer_set_cut (dest, gst_buffer_ref (m->cut));
  return TRUE;
}

static const GstMetaInfo *
gcc_cut_meta_get_info (void)
{
  static const GstMetaInfo *info = NULL;
  if (g_once_init_enter ((GstMetaInfo **) & info)) {
    const GstMetaInfo *i = gst_meta_register (gcc_cut_meta_api_get_type (),
        "GccCutMeta", sizeof (GccCutMeta), gcc_cut_meta_init,
        gcc_cut_meta_free, gcc_cut_meta_transform);
    g_once_init_leave ((GstMetaInfo **) & info, (GstMetaInfo *) i);
  }
  return info;
}

void
gcc_buffer_set_cut (GstBuffer * buf, GstBuffer * cut)
{
  GstMeta *m = gst_buffer_get_meta (buf, gcc_cut_meta_api_get_type ());
  if (!m && cut)
    m = gst_buffer_add_meta (buf, gcc_cut_meta_get_info (), NULL);
  if (m) {
    gst_clear_buffer (&((GccCutMeta *) m)->cut);
    ((GccCutMeta *) m)->cut = cut;
  }
}

GstBuffer *
gcc_buffer_get_cut (GstBuffer * buf)
{
  GstMeta *m = gst_buffer_get_meta (buf, gcc_cut_meta_api_get_type ());
  return m ? ((GccCutMeta *) m)->cut : NULL;
}

/* --------------------------------------------------------------- channels */

typedef struct
{
  GstBuffer *pic;               /* the cut-out; or the clip's picture, not shown */
  GstCaps *caps;
  gboolean shown;
  gint64 rt;                    /* running time, may be negative */
  GstClockTime duration;
  gboolean placed;
  gdouble alpha, posx, posy, width, height;
  gint op;
} Frame;

typedef enum { TAP_RUNNING, TAP_WAIT_FLUSH, TAP_WAIT_SEGMENT } TapState;

typedef struct _GccCutTap
{
  GstBaseTransform parent;
  gchar *channel;
  /* all below: with the lock */
  GQueue frames;
  guint32 seqnum;               /* of the last seek, 0 = none yet */
  TapState state;
  gboolean eos, started;
} GccCutTap;
typedef struct
{
  GstBaseTransformClass parent;
} GccCutTapClass;

/* One lock for all of them: it is held for moments, a few times per frame. */
static GMutex cut_lock;
static GCond cut_cond;
static GPtrArray *cut_taps;     /* started ones, the newest last */
static gint cut_missed;

/* More than the mixer ever leaves waiting: nobody takes them. */
#define MAX_FRAMES 16

static void
frame_free (Frame * f)
{
  gst_buffer_unref (f->pic);
  gst_clear_caps (&f->caps);
  g_free (f);
}

static void
tap_clear (GccCutTap * self)
{
  Frame *f;
  while ((f = g_queue_pop_head (&self->frames)))
    frame_free (f);
}

gint
gcc_cut_taps (void)
{
  gint n;
  g_mutex_lock (&cut_lock);
  n = cut_taps ? (gint) cut_taps->len : 0;
  g_mutex_unlock (&cut_lock);
  return n;
}

gint
gcc_cut_misses (void)
{
  return g_atomic_int_get (&cut_missed);
}

/* -------------------------------------------------------------- gcccuttap */

enum { PROP_0, PROP_CHANNEL, PROP_ZORDER };

static GstStaticPadTemplate tap_sink = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS ("video/x-raw(ANY)"));
static GstStaticPadTemplate tap_src = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS ("video/x-raw(ANY)"));

GType gcc_cut_tap_get_type (void);
G_DEFINE_TYPE (GccCutTap, gcc_cut_tap, GST_TYPE_BASE_TRANSFORM);

static GstFlowReturn
gcc_cut_tap_transform_ip (GstBaseTransform * trans, GstBuffer * buf)
{
  GccCutTap *self = (GccCutTap *) trans;
  GstBuffer *cut = gcc_buffer_get_cut (buf);
  const GESFrameCompositionMeta *m = (GESFrameCompositionMeta *)
      gst_buffer_get_meta (buf, GES_TYPE_META_FRAME_COMPOSITION);
  Frame *f;
  guint64 rt = 0;
  gint sign;

  if (!GST_BUFFER_PTS_IS_VALID (buf))
    return GST_FLOW_OK;
  sign = gst_segment_to_running_time_full (&trans->segment, GST_FORMAT_TIME,
      GST_BUFFER_PTS (buf), &rt);
  if (sign == 0)
    return GST_FLOW_OK;

  f = g_new0 (Frame, 1);
  f->shown = cut != NULL;
  f->pic = gst_buffer_ref (cut ? cut : buf);
  f->rt = sign > 0 ? (gint64) rt : -(gint64) rt;
  f->duration = GST_BUFFER_DURATION (buf);
  if (m) {
    f->placed = TRUE;
    f->alpha = m->alpha;
    f->posx = m->posx;
    f->posy = m->posy;
    f->width = m->width;
    f->height = m->height;
    f->op = m->operator;
  }
  f->caps = gst_pad_get_current_caps (GST_BASE_TRANSFORM_SINK_PAD (trans));
  if (cut && f->caps) {
    f->caps = gst_caps_make_writable (f->caps);
    gst_caps_set_simple (f->caps, "format", G_TYPE_STRING, "RGBA", NULL);
  }

  g_mutex_lock (&cut_lock);
  if (self->state == TAP_RUNNING) {
    g_queue_push_tail (&self->frames, f);
    if (g_queue_get_length (&self->frames) > MAX_FRAMES)
      frame_free (g_queue_pop_head (&self->frames));
    g_cond_broadcast (&cut_cond);
    f = NULL;
  }
  g_mutex_unlock (&cut_lock);
  if (f)
    frame_free (f);
  return GST_FLOW_OK;
}

static gboolean
gcc_cut_tap_sink_event (GstBaseTransform * trans, GstEvent * event)
{
  GccCutTap *self = (GccCutTap *) trans;

  g_mutex_lock (&cut_lock);
  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_FLUSH_STOP:
      tap_clear (self);
      self->eos = FALSE;
      if (self->state == TAP_WAIT_FLUSH)
        self->state = TAP_WAIT_SEGMENT;
      break;
    case GST_EVENT_SEGMENT:
      if (self->state == TAP_WAIT_SEGMENT)
        self->state = TAP_RUNNING;
      self->eos = FALSE;
      break;
    case GST_EVENT_EOS:
      if (self->state == TAP_RUNNING)
        self->eos = TRUE;
      break;
    default:
      break;
  }
  g_cond_broadcast (&cut_cond);
  g_mutex_unlock (&cut_lock);
  return GST_BASE_TRANSFORM_CLASS (gcc_cut_tap_parent_class)->sink_event (trans,
      event);
}

static gboolean
gcc_cut_tap_src_event (GstBaseTransform * trans, GstEvent * event)
{
  GccCutTap *self = (GccCutTap *) trans;
  if (GST_EVENT_TYPE (event) == GST_EVENT_SEEK) {
    GstSeekFlags flags;
    gst_event_parse_seek (event, NULL, NULL, &flags, NULL, NULL, NULL, NULL);
    g_mutex_lock (&cut_lock);
    /* (the same one again, over another way: it has been dealt with) */
    if (self->seqnum != gst_event_get_seqnum (event)) {
      self->seqnum = gst_event_get_seqnum (event);
      self->state = flags & GST_SEEK_FLAG_FLUSH ? TAP_WAIT_FLUSH
          : TAP_WAIT_SEGMENT;
      self->eos = FALSE;
      tap_clear (self);
      g_cond_broadcast (&cut_cond);
    }
    g_mutex_unlock (&cut_lock);
  }
  return GST_BASE_TRANSFORM_CLASS (gcc_cut_tap_parent_class)->src_event (trans,
      event);
}

static gboolean
gcc_cut_tap_start (GstBaseTransform * trans)
{
  GccCutTap *self = (GccCutTap *) trans;
  g_mutex_lock (&cut_lock);
  if (!cut_taps)
    cut_taps = g_ptr_array_new ();
  tap_clear (self);
  self->seqnum = 0;
  self->state = TAP_RUNNING;
  self->eos = FALSE;
  if (!self->started)
    g_ptr_array_add (cut_taps, self);
  self->started = TRUE;
  g_cond_broadcast (&cut_cond);
  g_mutex_unlock (&cut_lock);
  return TRUE;
}

static gboolean
gcc_cut_tap_stop (GstBaseTransform * trans)
{
  GccCutTap *self = (GccCutTap *) trans;
  g_mutex_lock (&cut_lock);
  if (self->started)
    g_ptr_array_remove (cut_taps, self);
  self->started = FALSE;
  tap_clear (self);
  g_cond_broadcast (&cut_cond);
  g_mutex_unlock (&cut_lock);
  return TRUE;
}

static void
gcc_cut_tap_set_property (GObject * object, guint id, const GValue * value,
    GParamSpec * pspec)
{
  GccCutTap *self = (GccCutTap *) object;
  if (id != PROP_CHANNEL) {
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    return;
  }
  g_mutex_lock (&cut_lock);
  g_free (self->channel);
  self->channel = g_value_dup_string (value);
  g_cond_broadcast (&cut_cond);
  g_mutex_unlock (&cut_lock);
}

static void
gcc_cut_tap_get_property (GObject * object, guint id, GValue * value,
    GParamSpec * pspec)
{
  if (id != PROP_CHANNEL) {
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
    return;
  }
  g_mutex_lock (&cut_lock);
  g_value_set_string (value, ((GccCutTap *) object)->channel);
  g_mutex_unlock (&cut_lock);
}

static void
gcc_cut_tap_finalize (GObject * object)
{
  gcc_cut_tap_stop (GST_BASE_TRANSFORM (object));
  g_free (((GccCutTap *) object)->channel);
  G_OBJECT_CLASS (gcc_cut_tap_parent_class)->finalize (object);
}

static void
gcc_cut_tap_class_init (GccCutTapClass * klass)
{
  GObjectClass *o = G_OBJECT_CLASS (klass);
  GstElementClass *e = GST_ELEMENT_CLASS (klass);
  GstBaseTransformClass *t = GST_BASE_TRANSFORM_CLASS (klass);
  o->set_property = gcc_cut_tap_set_property;
  o->get_property = gcc_cut_tap_get_property;
  o->finalize = gcc_cut_tap_finalize;
  g_object_class_install_property (o, PROP_CHANNEL,
      g_param_spec_string ("channel", "Channel",
          "Name of the gcccutsrc that shows the cut-out part", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  t->transform_ip = gcc_cut_tap_transform_ip;
  t->sink_event = gcc_cut_tap_sink_event;
  t->src_event = gcc_cut_tap_src_event;
  t->start = gcc_cut_tap_start;
  t->stop = gcc_cut_tap_stop;
  t->passthrough_on_same_caps = TRUE;
  gst_element_class_add_static_pad_template (e, &tap_sink);
  gst_element_class_add_static_pad_template (e, &tap_src);
  gst_element_class_set_static_metadata (e, "Cut-out tap",
      "Filter/Effect/Video", "Hands the part cut out of a clip's picture to "
      "the layer above", "GPU Cine Studio");
}

static void
gcc_cut_tap_init (GccCutTap * self)
{
  g_queue_init (&self->frames);
  gst_base_transform_set_passthrough (GST_BASE_TRANSFORM (self), TRUE);
}

/* -------------------------------------------------------------- gcccutsrc */

typedef struct
{
  GstPushSrc parent;
  gchar *channel;
  guint zorder;
  guint32 seqnum;               /* with the lock */
  guint32 coming;               /* of the seek about to be done */
  gboolean flushing;            /* with the lock */
  GstCaps *caps;                /* streaming thread */
} GccCutSrc;
typedef struct
{
  GstPushSrcClass parent;
} GccCutSrcClass;

GType gcc_cut_src_get_type (void);
G_DEFINE_TYPE (GccCutSrc, gcc_cut_src, GST_TYPE_PUSH_SRC);

/* with the lock */
static GccCutTap *
find_tap (const gchar * channel)
{
  for (guint i = cut_taps ? cut_taps->len : 0; i > 0; i--) {
    GccCutTap *t = g_ptr_array_index (cut_taps, i - 1);
    if (g_strcmp0 (t->channel, channel) == 0)
      return t;
  }
  return NULL;
}

/* The clip may still be opening its file: a warning after 5 s, no end. Without
 * the clip in the pipeline there will be nothing to show: after 3 s the end. */
#define NO_CLIP_US (3 * G_USEC_PER_SEC)
#define SLOW_US (5 * G_USEC_PER_SEC)

static GstFlowReturn
gcc_cut_src_create (GstPushSrc * src, GstBuffer ** out)
{
  GccCutSrc *self = (GccCutSrc *) src;
  GstSegment *seg = &GST_BASE_SRC (src)->segment;
  const gint64 begun = g_get_monotonic_time ();
  gint64 alone = begun;
  gboolean told = FALSE;
  Frame *f = NULL;
  GstClockTime pts, dur;
  GstBuffer *buf;
  GstMeta *m;

again:
  g_mutex_lock (&cut_lock);
  while (!f) {
    GccCutTap *t;
    const gint64 now = g_get_monotonic_time ();
    if (self->flushing) {
      g_mutex_unlock (&cut_lock);
      return GST_FLOW_FLUSHING;
    }
    t = find_tap (self->channel);
    if (t && t->state == TAP_RUNNING && t->seqnum == self->seqnum) {
      if ((f = g_queue_pop_head (&t->frames)))
        break;
      if (t->eos) {
        g_mutex_unlock (&cut_lock);
        return GST_FLOW_EOS;
      }
    }
    if (t)
      alone = now;
    else if (now - alone > NO_CLIP_US) {
      g_mutex_unlock (&cut_lock);
      g_atomic_int_inc (&cut_missed);
      g_warning ("gcccutsrc %s: its clip is not in the pipeline",
          self->channel);
      return GST_FLOW_EOS;
    }
    if (!told && now - begun > SLOW_US) {
      told = TRUE;
      g_atomic_int_inc (&cut_missed);
      g_warning ("gcccutsrc %s: no picture for 5 s (seek %u, clip %u, "
          "state %d)", self->channel, self->seqnum, t ? t->seqnum : 0,
          t ? (gint) t->state : -1);
    }
    g_cond_wait_until (&cut_cond, &cut_lock, now + G_USEC_PER_SEC);
  }
  g_mutex_unlock (&cut_lock);

  {
    /* the same place in this branch's segment */
    const gint64 pos = f->rt - (gint64) seg->base - (gint64) seg->offset
        + (gint64) seg->start;
    dur = f->duration;
    if (pos < (gint64) seg->start) {
      const gint64 early = (gint64) seg->start - pos;
      if (!GST_CLOCK_TIME_IS_VALID (dur) || early >= (gint64) dur) {
        frame_free (f);
        f = NULL;
        goto again;
      }
      dur -= early;
      pts = seg->start;
    } else
      pts = pos;
  }
  if (GST_CLOCK_TIME_IS_VALID (seg->stop) && pts >= seg->stop) {
    frame_free (f);
    return GST_FLOW_EOS;
  }

  if (f->caps && (!self->caps || !gst_caps_is_equal (f->caps, self->caps))) {
    gst_caps_replace (&self->caps, f->caps);
    if (!gst_base_src_set_caps (GST_BASE_SRC (src), f->caps)) {
      frame_free (f);
      return GST_FLOW_NOT_NEGOTIATED;
    }
  }
  buf = gst_buffer_copy (f->pic);       /* (its memory is shared) */
  while ((m = gst_buffer_get_meta (buf, GES_TYPE_META_FRAME_COMPOSITION)))
    gst_buffer_remove_meta (buf, m);
  if ((m = gst_buffer_get_meta (buf, gcc_cut_meta_api_get_type ())))
    gst_buffer_remove_meta (buf, m);
  if (f->placed) {
    GESFrameCompositionMeta *p = ges_buffer_add_frame_composition_meta (buf);
    p->alpha = f->shown ? f->alpha : 0.0;
    p->posx = f->posx;
    p->posy = f->posy;
    p->width = f->width;
    p->height = f->height;
    p->operator = f->op;
    GST_OBJECT_LOCK (self);
    p->zorder = self->zorder;
    GST_OBJECT_UNLOCK (self);
  }
  GST_LOG_OBJECT (self, "%" GST_TIME_FORMAT " shown %d alpha %f z %u, %fx%f",
      GST_TIME_ARGS (pts), f->shown, f->alpha, self->zorder, f->width,
      f->height);
  GST_BUFFER_PTS (buf) = pts;
  GST_BUFFER_DTS (buf) = GST_CLOCK_TIME_NONE;
  GST_BUFFER_DURATION (buf) = dur;
  GST_BUFFER_OFFSET (buf) = GST_BUFFER_OFFSET_END (buf) =
      GST_BUFFER_OFFSET_NONE;
  GST_BUFFER_FLAG_UNSET (buf, GST_BUFFER_FLAG_DISCONT);
  frame_free (f);
  *out = buf;
  return GST_FLOW_OK;
}

static gboolean
gcc_cut_src_event (GstBaseSrc * src, GstEvent * event)
{
  GccCutSrc *self = (GccCutSrc *) src;
  if (GST_EVENT_TYPE (event) == GST_EVENT_SEEK) {
    g_mutex_lock (&cut_lock);
    self->coming = gst_event_get_seqnum (event);
    g_mutex_unlock (&cut_lock);
  }
  return GST_BASE_SRC_CLASS (gcc_cut_src_parent_class)->event (src, event);
}

/* Runs flushed and with the streaming thread stopped: a frame of the new seek
 * taken before this would be thrown away by the flush. */
static gboolean
gcc_cut_src_do_seek (GstBaseSrc * src, GstSegment * segment)
{
  GccCutSrc *self = (GccCutSrc *) src;
  g_mutex_lock (&cut_lock);
  if (self->coming)
    self->seqnum = self->coming;
  g_mutex_unlock (&cut_lock);
  segment->position = segment->start;
  segment->time = segment->start;
  return TRUE;
}

static gboolean
gcc_cut_src_set_flushing (GccCutSrc * self, gboolean on)
{
  g_mutex_lock (&cut_lock);
  self->flushing = on;
  g_cond_broadcast (&cut_cond);
  g_mutex_unlock (&cut_lock);
  return TRUE;
}

static gboolean
gcc_cut_src_unlock (GstBaseSrc * src)
{
  return gcc_cut_src_set_flushing ((GccCutSrc *) src, TRUE);
}

static gboolean
gcc_cut_src_unlock_stop (GstBaseSrc * src)
{
  return gcc_cut_src_set_flushing ((GccCutSrc *) src, FALSE);
}

static gboolean
gcc_cut_src_start (GstBaseSrc * src)
{
  GccCutSrc *self = (GccCutSrc *) src;
  g_mutex_lock (&cut_lock);
  self->seqnum = self->coming = 0;
  self->flushing = FALSE;
  g_mutex_unlock (&cut_lock);
  gst_caps_replace (&self->caps, NULL);
  return TRUE;
}

static gboolean
gcc_cut_src_is_seekable (GstBaseSrc * src)
{
  return TRUE;
}

/* the caps come with the first picture */
static gboolean
gcc_cut_src_negotiate (GstBaseSrc * src)
{
  return TRUE;
}

static void
gcc_cut_src_set_property (GObject * object, guint id, const GValue * value,
    GParamSpec * pspec)
{
  GccCutSrc *self = (GccCutSrc *) object;
  if (id == PROP_CHANNEL) {
    g_mutex_lock (&cut_lock);
    g_free (self->channel);
    self->channel = g_value_dup_string (value);
    g_mutex_unlock (&cut_lock);
  } else if (id == PROP_ZORDER) {
    GST_OBJECT_LOCK (self);
    self->zorder = g_value_get_uint (value);
    GST_OBJECT_UNLOCK (self);
  } else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
gcc_cut_src_get_property (GObject * object, guint id, GValue * value,
    GParamSpec * pspec)
{
  GccCutSrc *self = (GccCutSrc *) object;
  if (id == PROP_CHANNEL) {
    g_mutex_lock (&cut_lock);
    g_value_set_string (value, self->channel);
    g_mutex_unlock (&cut_lock);
  } else if (id == PROP_ZORDER)
    g_value_set_uint (value, self->zorder);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
}

static void
gcc_cut_src_finalize (GObject * object)
{
  GccCutSrc *self = (GccCutSrc *) object;
  g_free (self->channel);
  gst_caps_replace (&self->caps, NULL);
  G_OBJECT_CLASS (gcc_cut_src_parent_class)->finalize (object);
}

static void
gcc_cut_src_class_init (GccCutSrcClass * klass)
{
  GObjectClass *o = G_OBJECT_CLASS (klass);
  GstElementClass *e = GST_ELEMENT_CLASS (klass);
  GstBaseSrcClass *b = GST_BASE_SRC_CLASS (klass);
  o->set_property = gcc_cut_src_set_property;
  o->get_property = gcc_cut_src_get_property;
  o->finalize = gcc_cut_src_finalize;
  g_object_class_install_property (o, PROP_CHANNEL,
      g_param_spec_string ("channel", "Channel",
          "Name of the gcccuttap the pictures come from", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (o, PROP_ZORDER,
      g_param_spec_uint ("zorder", "Z order", "Place among the mixer's layers",
          0, G_MAXUINT, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  b->start = gcc_cut_src_start;
  b->event = gcc_cut_src_event;
  b->do_seek = gcc_cut_src_do_seek;
  b->unlock = gcc_cut_src_unlock;
  b->unlock_stop = gcc_cut_src_unlock_stop;
  b->is_seekable = gcc_cut_src_is_seekable;
  b->negotiate = gcc_cut_src_negotiate;
  GST_PUSH_SRC_CLASS (klass)->create = gcc_cut_src_create;
  gst_element_class_add_static_pad_template (e, &tap_src);
  gst_element_class_set_static_metadata (e, "Cut-out source", "Source/Video",
      "The part cut out of a clip's picture, as a layer of its own",
      "GPU Cine Studio");
}

static void
gcc_cut_src_init (GccCutSrc * self)
{
  gst_base_src_set_format (GST_BASE_SRC (self), GST_FORMAT_TIME);
}

gboolean
gcc_cut_register (void)
{
  GST_DEBUG_CATEGORY_INIT (gcc_cut_debug, "gcccut", 0, "Track Between");
  return gst_element_register (NULL, "gcccuttap", GST_RANK_NONE,
      gcc_cut_tap_get_type ())
      && gst_element_register (NULL, "gcccutsrc", GST_RANK_NONE,
      gcc_cut_src_get_type ());
}
