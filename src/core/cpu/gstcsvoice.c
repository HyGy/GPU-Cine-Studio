/* gcsvoice: see gstcsvoice.h. In place, no delay, no state: a buffer's place in the cleaned
 * sound comes from its time alone, so a jump, a cut or the export cannot shift the two. */
#include "gstcsvoice.h"

#include <gst/audio/audio.h>
#include <gst/audio/gstaudiofilter.h>
#include <string.h>

#define RATE 48000

typedef struct _GstCsVoice
{
  GstAudioFilter parent;
  /* object lock */
  gchar *location;
  gdouble strength;
  gint64 time_offset;
  GMappedFile *file;            /* NULL: nothing to mix */
  gsize data;                   /* where the samples start */
  guint64 frames;
  guint channels;
  gdouble last;                 /* the strength the last buffer ended with, < 0: none */
} GstCsVoice;

typedef struct _GstCsVoiceClass
{
  GstAudioFilterClass parent_class;
} GstCsVoiceClass;

enum { PROP_0, PROP_LOCATION, PROP_STRENGTH, PROP_TIME_OFFSET };

#define CAPS "audio/x-raw, format=(string)" GST_AUDIO_NE (F32) ", rate=(int)48000, " \
    "channels=(int)[1, 64], layout=(string)interleaved"

GType gst_cs_voice_get_type (void);
G_DEFINE_TYPE (GstCsVoice, gst_cs_voice, GST_TYPE_AUDIO_FILTER)
GST_DEBUG_CATEGORY_STATIC (voice_debug);
#define GST_CAT_DEFAULT voice_debug

/* The samples of a WAV file; NULL when it is not one of ours. The size in its header is not used
 * (it is too small a number for very long recordings), the length of the file is. */
static GMappedFile *
open_sound (const gchar * path, gsize * data, guint64 * frames, guint * channels)
{
  GMappedFile *f;
  const guint8 *p;
  gsize n, at = 12;
  guint ch = 0;

  if (!path || !*path || !(f = g_mapped_file_new (path, FALSE, NULL)))
    return NULL;
  p = (const guint8 *) g_mapped_file_get_contents (f);
  n = g_mapped_file_get_length (f);
  if (n >= 44 && !memcmp (p, "RIFF", 4) && !memcmp (p + 8, "WAVE", 4)) {
    while (at + 8 <= n) {
      guint32 size = GST_READ_UINT32_LE (p + at + 4);
      if (!memcmp (p + at, "fmt ", 4) && size >= 16 && at + 24 <= n) {
        ch = GST_READ_UINT16_LE (p + at + 10);
        if (GST_READ_UINT32_LE (p + at + 12) != RATE || GST_READ_UINT16_LE (p + at + 22) != 16 || ch > 2)
          break;
      } else if (!memcmp (p + at, "data", 4) && ch > 0) {
        *data = at + 8;
        *frames = (n - *data) / (2 * ch);
        *channels = ch;
        return f;
      }
      at += 8 + (gsize) size + (size & 1);
    }
  }
  g_mapped_file_unref (f);
  return NULL;
}

static void
set_location (GstCsVoice * self, const gchar * path)
{
  gsize data = 0;
  guint64 frames = 0;
  guint channels = 0;
  GMappedFile *f = open_sound (path, &data, &frames, &channels), *old;
  gchar *old_path;

  if (!f && path && *path)
    GST_WARNING_OBJECT (self, "cannot use %s", path);
  GST_OBJECT_LOCK (self);
  old = self->file;
  old_path = self->location;
  self->file = f;
  self->location = g_strdup (path);
  self->data = data;
  self->frames = frames;
  self->channels = channels;
  GST_OBJECT_UNLOCK (self);
  if (old)
    g_mapped_file_unref (old);
  g_free (old_path);
}

static void
gst_cs_voice_set_property (GObject * object, guint id, const GValue * value, GParamSpec * pspec)
{
  GstCsVoice *self = (GstCsVoice *) object;

  if (id == PROP_LOCATION) {
    set_location (self, g_value_get_string (value));
    return;
  }
  GST_OBJECT_LOCK (self);
  if (id == PROP_STRENGTH)
    self->strength = g_value_get_double (value);
  else if (id == PROP_TIME_OFFSET)
    self->time_offset = g_value_get_int64 (value);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
  GST_OBJECT_UNLOCK (self);
}

static void
gst_cs_voice_get_property (GObject * object, guint id, GValue * value, GParamSpec * pspec)
{
  GstCsVoice *self = (GstCsVoice *) object;

  GST_OBJECT_LOCK (self);
  if (id == PROP_LOCATION)
    g_value_set_string (value, self->location);
  else if (id == PROP_STRENGTH)
    g_value_set_double (value, self->strength);
  else if (id == PROP_TIME_OFFSET)
    g_value_set_int64 (value, self->time_offset);
  else
    G_OBJECT_WARN_INVALID_PROPERTY_ID (object, id, pspec);
  GST_OBJECT_UNLOCK (self);
}

static GstFlowReturn
gst_cs_voice_transform_ip (GstBaseTransform * trans, GstBuffer * buf)
{
  GstCsVoice *self = (GstCsVoice *) trans;
  const guint out_channels = GST_AUDIO_FILTER_CHANNELS (self);
  GstClockTime t;
  GMappedFile *file;
  GstMapInfo map;
  gsize data;
  gint64 offset, first, total;
  guint channels, c;
  gdouble to, from;

  t = gst_segment_to_stream_time (&trans->segment, GST_FORMAT_TIME, GST_BUFFER_PTS (buf));
  if (!GST_CLOCK_TIME_IS_VALID (t))
    return GST_FLOW_OK;
  gst_object_sync_values (GST_OBJECT (self), t);

  GST_OBJECT_LOCK (self);
  file = self->file ? g_mapped_file_ref (self->file) : NULL;
  data = self->data;
  total = (gint64) self->frames;
  channels = self->channels;
  offset = self->time_offset;
  to = self->strength / 100.0;
  from = self->last < 0 || GST_BUFFER_IS_DISCONT (buf) ? to : self->last;
  self->last = to;
  GST_OBJECT_UNLOCK (self);
  if (!file)
    return GST_FLOW_OK;

  offset += (gint64) t;
  /* the nearest sample */
  first = offset >= 0 ? (gint64) gst_util_uint64_scale_round (offset, RATE, GST_SECOND)
      : -(gint64) gst_util_uint64_scale_round (-offset, RATE, GST_SECOND);
  if ((to > 0 || from > 0) && gst_buffer_map (buf, &map, GST_MAP_READWRITE)) {
    const gint16 *in = (const gint16 *) (g_mapped_file_get_contents (file) + data);
    gfloat *out = (gfloat *) map.data;
    const gint64 n = map.size / (sizeof (gfloat) * out_channels);
    gint64 i;

    for (i = MAX (0, -first); i < n && first + i < total; i++) {
      /* the slider moves in steps: spread over the buffer they make no clicks */
      const gfloat a = (gfloat) (from + (to - from) * (gdouble) (i + 1) / (gdouble) n);
      const gint16 *clean = in + (first + i) * channels;
      for (c = 0; c < out_channels; c++) {
        gfloat *s = out + i * out_channels + c;
        gint16 v;
        memcpy (&v, clean + MIN (c, channels - 1), 2);
        *s += a * ((gfloat) GINT16_FROM_LE (v) / 32768.0f - *s);
      }
    }
    gst_buffer_unmap (buf, &map);
  }
  g_mapped_file_unref (file);
  return GST_FLOW_OK;
}

static gboolean
gst_cs_voice_start (GstBaseTransform * trans)
{
  ((GstCsVoice *) trans)->last = -1;
  return TRUE;
}

static void
gst_cs_voice_finalize (GObject * object)
{
  GstCsVoice *self = (GstCsVoice *) object;

  if (self->file)
    g_mapped_file_unref (self->file);
  g_free (self->location);
  G_OBJECT_CLASS (gst_cs_voice_parent_class)->finalize (object);
}

static void
gst_cs_voice_class_init (GstCsVoiceClass * klass)
{
  GObjectClass *object = G_OBJECT_CLASS (klass);
  GstBaseTransformClass *trans = GST_BASE_TRANSFORM_CLASS (klass);
  GstCaps *caps = gst_caps_from_string (CAPS);

  GST_DEBUG_CATEGORY_INIT (voice_debug, "gcsvoice", 0, "Clean Voice");
  object->set_property = gst_cs_voice_set_property;
  object->get_property = gst_cs_voice_get_property;
  object->finalize = gst_cs_voice_finalize;
  g_object_class_install_property (object, PROP_LOCATION,
      g_param_spec_string ("location", "Location", "The cleaned sound of the recording (WAV)",
          NULL, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object, PROP_STRENGTH,
      g_param_spec_double ("strength", "Strength", "How much of the cleaned sound, 0..100",
          0, 100, 100, G_PARAM_READWRITE | GST_PARAM_CONTROLLABLE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (object, PROP_TIME_OFFSET,
      g_param_spec_int64 ("time-offset", "Time offset", "Media time of stream time 0 (ns)",
          G_MININT64, G_MAXINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  gst_audio_filter_class_add_pad_templates (GST_AUDIO_FILTER_CLASS (klass), caps);
  gst_caps_unref (caps);
  gst_element_class_set_static_metadata (GST_ELEMENT_CLASS (klass), "Clean Voice",
      "Filter/Effect/Audio", "Mixes a recording's cleaned sound over the original", "GPU Cine Studio");
  trans->transform_ip = gst_cs_voice_transform_ip;
  trans->start = gst_cs_voice_start;
}

static void
gst_cs_voice_init (GstCsVoice * self)
{
  self->strength = 100;
  self->last = -1;
}

gboolean
gst_cs_voice_register (void)
{
  return gst_element_register (NULL, "gcsvoice", GST_RANK_NONE, gst_cs_voice_get_type ());
}
