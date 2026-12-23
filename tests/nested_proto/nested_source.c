#include "nested_source.h"
#include "nested_bridge.h"

guint64 gcs_nested_queue_ns = 0;
gint gcs_nested_unpremultiply = 1;
gint gcs_nested_use_bridge = 1;

typedef struct { gint refs; GcsNestedSpec *s; } SpecBox;
static void box_unref (SpecBox * b)
{
  if (!g_atomic_int_dec_and_test (&b->refs)) return;
  if (b->s->free_user) b->s->free_user (b->s->user);
  g_free (b->s);
  g_free (b);
}
static GQuark q_spec, q_inner;
static void quarks (void)
{
  if (!q_spec) { q_inner = g_quark_from_static_string ("gcs-nested-inner"); q_spec = g_quark_from_static_string ("gcs-nested-spec"); }
}

static GstElement *
make_source (GESSource * src, GESTrackType type)
{
  SpecBox *box = g_object_get_qdata (G_OBJECT (src), q_spec);
  g_return_val_if_fail (box, NULL);
  GESTimeline *tl = box->s->build (type, box->s->user);
  gboolean video = type == GES_TRACK_TYPE_VIDEO, gl = !g_strcmp0 (g_getenv ("GES_GL_MODE"), "1");
  g_object_set_qdata (G_OBJECT (src), q_inner, tl);     /* borrowed; the bin holds the ref */
  GstElement *bin;
  if (gcs_nested_use_bridge) {
    bin = gcs_nested_bridge_new (tl, video, gl, ges_timeline_get_duration (tl));
  } else {
    bin = gst_element_factory_make ("gessrc", NULL);
    g_object_set (bin, "timeline", tl, NULL);
  }
  if (!gcs_nested_use_bridge && gcs_nested_queue_ns) {
    GstIterator *it = gst_bin_iterate_elements (GST_BIN (bin));
    GValue v = G_VALUE_INIT;
    while (gst_iterator_next (it, &v) == GST_ITERATOR_OK) {
      GstElement *e = g_value_get_object (&v);
      GstElementFactory *f = gst_element_get_factory (e);
      if (f && !g_strcmp0 (GST_OBJECT_NAME (f), "queue"))
        g_object_set (e, "max-size-time", gcs_nested_queue_ns, NULL);
      g_value_reset (&v);
    }
    g_value_unset (&v);
    gst_iterator_free (it);
  }
  /* one "src" pad, so GES links it at once */
  GstElement *top = gst_bin_new (NULL), *last = bin;
  gst_bin_add (GST_BIN (top), bin);
  if (video && gl && gcs_nested_unpremultiply) {
    /* glvideomixer over a transparent background leaves rgb multiplied by
     * alpha; the outer mixer expects straight alpha. */
    GstElement *sh = gst_element_factory_make ("glshader", NULL);
    /* both stages given, same version: a fragment alone is linked with
     * GStreamer's default vertex stage of another version, which NVIDIA
     * accepts and Mesa refuses. (The feature proper: a gcc* element.) */
    g_object_set (sh, "vertex",
        "#version 150\nin vec4 a_position; in vec2 a_texcoord; out vec2 v_texcoord;\n"
        "void main(){ gl_Position = a_position; v_texcoord = a_texcoord; }",
        "fragment",
        "#version 150\nin vec2 v_texcoord; out vec4 fragColor; uniform sampler2D tex;\n"
        "void main(){ vec4 c = texture(tex, v_texcoord);\n"
        " fragColor = c.a > 0.0 ? vec4(min(c.rgb / c.a, 1.0), c.a) : vec4(0.0); }", NULL);
    gst_bin_add (GST_BIN (top), sh);
    last = sh;
  }
  GstPad *p = gst_element_get_static_pad (bin, gcs_nested_use_bridge ? "src" : video ? "video_0" : "audio_0");
  if (last != bin) {
    GstPad *s = gst_element_get_static_pad (last, "sink");
    gst_pad_link (p, s);
    gst_object_unref (s);
    gst_object_unref (p);
    p = gst_element_get_static_pad (last, "src");
  }
  gst_element_add_pad (top, gst_ghost_pad_new ("src", p));
  gst_object_unref (p);
  return top;
}

typedef struct { GESVideoSource parent; } GcsNestedVideoSource;
typedef struct { GESVideoSourceClass parent; } GcsNestedVideoSourceClass;
G_DEFINE_TYPE (GcsNestedVideoSource, gcs_nested_video_source, GES_TYPE_VIDEO_SOURCE)
static GstElement *nv_create (GESSource * s) { return make_source (s, GES_TRACK_TYPE_VIDEO); }
static gboolean nv_size (GESVideoSource * s, gint * w, gint * h)
{
  SpecBox *box = g_object_get_qdata (G_OBJECT (s), q_spec);
  if (!box) return FALSE;
  *w = box->s->width; *h = box->s->height;
  return TRUE;
}
static void gcs_nested_video_source_class_init (GcsNestedVideoSourceClass * k)
{
  GES_SOURCE_CLASS (k)->create_source = nv_create;
  GES_VIDEO_SOURCE_CLASS (k)->ABI.abi.get_natural_size = nv_size;
}
static void gcs_nested_video_source_init (GcsNestedVideoSource * s) { }

typedef struct { GESAudioSource parent; } GcsNestedAudioSource;
typedef struct { GESAudioSourceClass parent; } GcsNestedAudioSourceClass;
G_DEFINE_TYPE (GcsNestedAudioSource, gcs_nested_audio_source, GES_TYPE_AUDIO_SOURCE)
static GstElement *na_create (GESSource * s) { return make_source (s, GES_TRACK_TYPE_AUDIO); }
static void gcs_nested_audio_source_class_init (GcsNestedAudioSourceClass * k)
{
  GES_SOURCE_CLASS (k)->create_source = na_create;
}
static void gcs_nested_audio_source_init (GcsNestedAudioSource * s) { }

typedef struct { GESSourceClip parent; } GcsNestedClip;
typedef struct { GESSourceClipClass parent; } GcsNestedClipClass;
G_DEFINE_TYPE (GcsNestedClip, gcs_nested_clip, GES_TYPE_SOURCE_CLIP)
static GESTrackElement *clip_element (GESClip * clip, GESTrackType type)
{
  SpecBox *box = g_object_get_qdata (G_OBJECT (clip), q_spec);
  GType t = type == GES_TRACK_TYPE_VIDEO ? gcs_nested_video_source_get_type ()
      : type == GES_TRACK_TYPE_AUDIO ? gcs_nested_audio_source_get_type () : 0;
  if (!t || !box) return NULL;
  GESTrackElement *e = g_object_new (t, "track-type", type, NULL);
  g_atomic_int_inc (&box->refs);
  g_object_set_qdata_full (G_OBJECT (e), q_spec, box, (GDestroyNotify) box_unref);
  /* setting the asset is what makes GES call create_source() */
  GESAsset *a = ges_asset_request (t, NULL, NULL);
  ges_extractable_set_asset (GES_EXTRACTABLE (e), a);
  gst_object_unref (a);
  return e;
}
static void gcs_nested_clip_class_init (GcsNestedClipClass * k)
{
  GES_CLIP_CLASS (k)->create_track_element = clip_element;
}
static void gcs_nested_clip_init (GcsNestedClip * c) { }

GESClip *gcs_nested_clip_new (GcsNestedSpec * spec, GESTrackType types)
{
  quarks ();
  SpecBox *box = g_new0 (SpecBox, 1);
  box->refs = 1; box->s = spec;
  GESClip *c = g_object_new (gcs_nested_clip_get_type (), "supported-formats", types, NULL);
  g_object_set_qdata_full (G_OBJECT (c), q_spec, box, (GDestroyNotify) box_unref);
  return c;
}

GESTimeline *gcs_nested_clip_inner (GESClip * clip, GESTrackType type)
{
  quarks ();
  GESTrackElement *e = ges_clip_find_track_element (clip, NULL, type == GES_TRACK_TYPE_VIDEO
      ? gcs_nested_video_source_get_type () : gcs_nested_audio_source_get_type ());
  if (!e) return NULL;
  GESTimeline *t = g_object_get_qdata (G_OBJECT (e), q_inner);
  gst_object_unref (e);
  return t;
}
