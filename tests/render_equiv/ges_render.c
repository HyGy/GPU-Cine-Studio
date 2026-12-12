/* Headless GES render harness for tests/render_equiv (GL export).
 *
 * Builds a GES timeline the way RenderEngine::start() does (GL or CPU
 * timeline mode, RGBA canvas restriction caps, the GL RGBA->YUV
 * "render-video-filter" of patches/ges-gl-mode.patch) and renders it with a
 * chosen encoder. Runs on surfaceless EGL (see run.sh), so the GL graph can
 * be exercised on every GPU vendor present without an X display.
 *
 *   ges_render --clip URI [--clip URI ...] --out FILE [options]
 *     --clip URI          video clip (appended back to back on one layer;
 *                         URI[@inpoint_s@duration_s])
 *     --overlay URI       second layer clip (alpha 0.5) over the first clip
 *     --effect DESC       GES effect bin description added to every clip
 *     --gl 0|1            GL timeline mode (default 1)
 *     --no-filter         GL mode without the render filter (expected to fail)
 *     --canvas WxH        mixing size (default 640x360)
 *     --size WxH          output size (default = canvas)
 *     --fps N/D           (default 25/1)
 *     --container mp4|mkv (default mkv)
 *     --codec h264|h265   (default h264)
 *     --encoder NAME      encoder factory (default x264enc)
 *     --pixfmt FMT        render format NV12|I420 (default: I420 for x264enc,
 *                         else NV12)
 *     --props "k=v;k=v"   encoder properties
 *     --profile P         codec profile in the format caps (e.g. high-4:4:4)
 *     --tap DIR --tap-frames i,j,..   dump RGBA canvas frames entering the
 *                         filter (same as GCS_RENDER_TAP in the app)
 *     --cancel-ms N       set the pipeline to NULL after N ms (cancel path)
 *     --repeat N          build/run/destroy N times (leak/refcount checks)
 *     --wipe NICK         transition between the first two --clip s (GES
 *                         nick: crossfade, bar-wipe-lr, clock-cw12, ...;
 *                         a number is the vtype value). The clips overlap by
 *                         --overlap seconds (default 1.6, 40 frames at 25 fps:
 *                         transition frames 60..99).
 *     --wipe-mode explicit|app|app-twice|auto
 *                         explicit: the transition clip is created with its
 *                         vtype and added (the pending_type path, the
 *                         transition is built as a wipe); app (default):
 *                         auto-transition (a crossfade), then vtype set, then
 *                         commit - what TimelineEngine/RenderEngine do;
 *                         app-twice: like app, then a second vtype change
 *                         (to --wipe2) after the timeline was committed, to
 *                         exercise the in-place switch
 *                         auto: the auto-transition's own crossfade, vtype never
 *                         set (what a plain dissolve does in the app)
 *     --wipe2 NICK        second type for app-twice
 *     --late-type NICK    set the transition's vtype only after the pipeline
 *                         reached PAUSED, i.e. on an already built transition
 *                         element (in-place switch; today's libges refuses
 *                         crossfade -> wipe there: RESULT wipe ... REFUSED)
 *     --invert 0|1        the transition's "invert" child property (GES
 *                         default: 1) / --border N the "border" one
 *     --list-types        print "TYPE value nick" for every GES transition type
 *
 * Exit 0 = EOS reached (or cancelled as asked), 1 = error, 2 = usage.
 * Prints "RESULT ..." lines for the driver script.
 */
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/pbutils/encoding-profile.h>
#include <ges/ges.h>
#include "gstglwipe.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  GPtrArray *clips, *overlays;
  const gchar *effect, *out, *container, *codec, *encoder, *pixfmt, *props;
  const gchar *tap_dir, *profile;
  GHashTable *tap_frames;
  gboolean gl, filter;
  gint cw, ch, ow, oh, fps_n, fps_d, cancel_ms, repeat;
  const gchar *wipe, *wipe2, *wipe_mode, *late_type;
  gdouble overlap;
  gint wipe_invert, wipe_border;
} Opts;

typedef struct {
  Opts *o;
  GMainLoop *loop;
  gboolean ok, eos;
  GstElement *pipeline;
} Run;

static gboolean
parse_wh (const gchar * s, gint * w, gint * h)
{
  return sscanf (s, "%dx%d", w, h) == 2;
}

static GstPadProbeReturn
tap_probe (GstPad * pad, GstPadProbeInfo * info, gpointer data)
{
  Opts *o = data;
  GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER (info);
  GstCaps *caps;
  GstVideoInfo vi;
  GstVideoFrame f;
  gint64 idx;

  if (!GST_BUFFER_PTS_IS_VALID (buf))
    return GST_PAD_PROBE_OK;
  idx = gst_util_uint64_scale_round (GST_BUFFER_PTS (buf), o->fps_n,
      (guint64) o->fps_d * GST_SECOND);
  if (!g_hash_table_remove (o->tap_frames, GINT_TO_POINTER ((gint) idx)))
    return GST_PAD_PROBE_OK;
  caps = gst_pad_get_current_caps (pad);
  if (caps && gst_video_info_from_caps (&vi, caps)
      && gst_video_frame_map (&f, &vi, buf, GST_MAP_READ)) {
    gchar *path = g_strdup_printf ("%s/render_%" G_GINT64_FORMAT ".rgba",
        o->tap_dir, idx);
    FILE *fp = fopen (path, "wb");
    gint y;
    for (y = 0; fp && y < GST_VIDEO_FRAME_HEIGHT (&f); y++)
      fwrite ((guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&f, 0) +
          y * GST_VIDEO_FRAME_PLANE_STRIDE (&f, 0), 1,
          GST_VIDEO_FRAME_WIDTH (&f) * 4, fp);
    if (fp)
      fclose (fp);
    g_print ("TAP %s\n", path);
    g_free (path);
    gst_video_frame_unmap (&f);
  }
  if (caps)
    gst_caps_unref (caps);
  return GST_PAD_PROBE_OK;
}

static void
log_converters (GstElement * pipeline)
{
  GstElement *eb = gst_bin_get_by_name (GST_BIN (pipeline),
      "internal-encodebin");
  GstIterator *it;
  GValue v = G_VALUE_INIT;
  gboolean done = FALSE;

  if (!eb)
    return;
  it = gst_bin_iterate_recurse (GST_BIN (eb));
  while (!done) {
    switch (gst_iterator_next (it, &v)) {
      case GST_ITERATOR_OK:{
        GstElement *e = g_value_get_object (&v);
        GstElementFactory *f = gst_element_get_factory (e);
        const gchar *n = f ? GST_OBJECT_NAME (f) : "";
        if (g_str_has_prefix (n, "videoconvert") || !strcmp (n, "videoscale"))
          g_print ("RESULT converter %s %s\n", n,
              gst_base_transform_is_passthrough (GST_BASE_TRANSFORM (e)) ?
              "passthrough" : "ACTIVE");
        g_value_reset (&v);
        break;
      }
      case GST_ITERATOR_RESYNC:
        gst_iterator_resync (it);
        break;
      default:
        done = TRUE;
    }
  }
  g_value_unset (&v);
  gst_iterator_free (it);
  gst_object_unref (eb);
}

static gboolean
bus_cb (GstBus * bus, GstMessage * m, gpointer data)
{
  Run *r = data;
  switch (GST_MESSAGE_TYPE (m)) {
    case GST_MESSAGE_EOS:
      r->eos = r->ok = TRUE;
      g_main_loop_quit (r->loop);
      break;
    case GST_MESSAGE_ERROR:{
      GError *e;
      gchar *d;
      gst_message_parse_error (m, &e, &d);
      g_print ("RESULT error %s | %s\n", e->message, d ? d : "");
      g_error_free (e);
      g_free (d);
      r->ok = FALSE;
      g_main_loop_quit (r->loop);
      break;
    }
    case GST_MESSAGE_STATE_CHANGED:
      if (GST_MESSAGE_SRC (m) == GST_OBJECT (r->pipeline)) {
        GstState o, n;
        gst_message_parse_state_changed (m, &o, &n, NULL);
        if (n == GST_STATE_PLAYING && o == GST_STATE_PAUSED) {
          log_converters (r->pipeline);
          GST_DEBUG_BIN_TO_DOT_FILE (GST_BIN (r->pipeline),
              GST_DEBUG_GRAPH_SHOW_ALL, "ges_render_playing");
        }
      }
      break;
    default:
      break;
  }
  return TRUE;
}

static gboolean
cancel_cb (gpointer data)
{
  Run *r = data;
  g_print ("RESULT cancel\n");
  r->ok = TRUE;
  g_main_loop_quit (r->loop);
  return G_SOURCE_REMOVE;
}

static GESClip *
add_clip (GESLayer * layer, const gchar * spec, GstClockTime start,
    GstClockTime * dur_out, const gchar * effect)
{
  gchar **p = g_strsplit (spec, "@", 3);
  GError *err = NULL;
  GESUriClipAsset *a = ges_uri_clip_asset_request_sync (p[0], &err);
  GstClockTime inpoint = p[1] ? (GstClockTime) (g_ascii_strtod (p[1],
          NULL) * GST_SECOND) : 0;
  GstClockTime dur;
  GESClip *c;

  if (!a) {
    g_printerr ("asset %s: %s\n", p[0], err ? err->message : "?");
    g_strfreev (p);
    return NULL;
  }
  dur = (p[1] && p[2]) ? (GstClockTime) (g_ascii_strtod (p[2],
          NULL) * GST_SECOND) : ges_uri_clip_asset_get_duration (a) - inpoint;
  c = ges_layer_add_asset (layer, GES_ASSET (a), start, inpoint, dur,
      GES_TRACK_TYPE_VIDEO);
  gst_object_unref (a);
  if (c && effect) {
    GESEffect *fx = ges_effect_new (effect);
    if (!fx || !ges_container_add (GES_CONTAINER (c), GES_TIMELINE_ELEMENT (fx)))
      g_printerr ("effect '%s' could not be added\n", effect);
  }
  *dur_out = dur;
  g_strfreev (p);
  return c;
}

/* Same bin as RenderEngine.cpp makeGlRenderFilter() */
static GstElement *
make_filter (const gchar * fmt)
{
  GstElement *bin = gst_bin_new ("gcs-render-filter");
  GstElement *conv = gst_element_factory_make ("glcolorconvert", NULL);
  GstElement *glcaps = gst_element_factory_make ("capsfilter", NULL);
  GstElement *dl = gst_element_factory_make ("gldownload", NULL);
  GstElement *syscaps = gst_element_factory_make ("capsfilter", NULL);
  GstCaps *c;
  GstPad *p;

  if (!conv || !glcaps || !dl || !syscaps)
    return NULL;
  c = gst_caps_new_simple ("video/x-raw", "format", G_TYPE_STRING, fmt,
      "colorimetry", G_TYPE_STRING, "bt709", NULL);
  g_object_set (syscaps, "caps", c, NULL);
  c = gst_caps_make_writable (c);
  gst_caps_set_features_simple (c, gst_caps_features_new ("memory:GLMemory",
          NULL));
  g_object_set (glcaps, "caps", c, NULL);
  gst_caps_unref (c);
  gst_bin_add_many (GST_BIN (bin), conv, glcaps, dl, syscaps, NULL);
  gst_element_link_many (conv, glcaps, dl, syscaps, NULL);
  p = gst_element_get_static_pad (conv, "sink");
  gst_element_add_pad (bin, gst_ghost_pad_new ("sink", p));
  gst_object_unref (p);
  p = gst_element_get_static_pad (syscaps, "src");
  gst_element_add_pad (bin, gst_ghost_pad_new ("src", p));
  gst_object_unref (p);
  return bin;
}

static gboolean
parse_vtype (const gchar * nick, GESVideoStandardTransitionType * out)
{
  GEnumClass *k = g_type_class_ref (GES_VIDEO_STANDARD_TRANSITION_TYPE_TYPE);
  GEnumValue *v = g_enum_get_value_by_nick (k, nick);

  if (!v && nick[0] >= '0' && nick[0] <= '9')
    v = g_enum_get_value (k, atoi (nick));
  g_type_class_unref (k);
  if (!v)
    return FALSE;
  *out = v->value;
  return TRUE;
}

/* the "invert"/"border" child properties of every video transition */
static void
set_wipe_children (GESTimeline * tl, Opts * o)
{
  GList *l, *layers = ges_timeline_get_layers (tl);

  for (l = layers; l; l = l->next) {
    GList *c, *clips = ges_layer_get_clips (l->data);

    for (c = clips; c; c = c->next) {
      GESTrackElement *el;

      if (!GES_IS_TRANSITION_CLIP (c->data))
        continue;
      el = ges_clip_find_track_element (c->data, NULL, GES_TYPE_VIDEO_TRANSITION);
      if (!el)
        continue;
      if (o->wipe_invert >= 0) {
        GValue v = G_VALUE_INIT;

        g_value_init (&v, G_TYPE_BOOLEAN);
        g_value_set_boolean (&v, o->wipe_invert);
        if (!ges_timeline_element_set_child_property (GES_TIMELINE_ELEMENT (el),
                "invert", &v))
          g_print ("RESULT wipe invert child property not settable\n");
      }
      if (o->wipe_border >= 0) {
        GValue v = G_VALUE_INIT;

        g_value_init (&v, G_TYPE_INT);
        g_value_set_int (&v, o->wipe_border);
        if (!ges_timeline_element_set_child_property (GES_TIMELINE_ELEMENT (el),
                "border", &v))
          g_print ("RESULT wipe border child property not settable\n");
      }
      gst_object_unref (el);
    }
    g_list_free_full (clips, gst_object_unref);
  }
  g_list_free_full (layers, gst_object_unref);
}

/* sets vtype on every transition clip, the way GesTransitions.cpp does */
static void
set_wipe_vtype (GESTimeline * tl, const gchar * nick, gboolean report)
{
  GESVideoStandardTransitionType t;
  GList *l, *layers = ges_timeline_get_layers (tl);

  if (!parse_vtype (nick, &t)) {
    g_printerr ("unknown transition type %s\n", nick);
    exit (2);
  }
  for (l = layers; l; l = l->next) {
    GList *c, *clips = ges_layer_get_clips (l->data);

    for (c = clips; c; c = c->next) {
      GESVideoStandardTransitionType got = 0;

      if (!GES_IS_TRANSITION_CLIP (c->data))
        continue;
      g_object_set (c->data, "vtype", t, NULL);
      g_object_get (c->data, "vtype", &got, NULL);
      if (report)
        g_print ("RESULT wipe vtype requested %d (%s) now %d -> %s\n", t, nick,
            got, got == t ? "applied" : "REFUSED");
    }
    g_list_free_full (clips, gst_object_unref);
  }
  g_list_free_full (layers, gst_object_unref);
}

static gboolean
run_once (Opts * o)
{
  Run r = { o, NULL, FALSE, FALSE, NULL };
  GESTimeline *tl;
  GESLayer *layer;
  GESTrack *vt;
  GstCaps *caps;
  GstClockTime t = 0, d;
  guint i;
  GstEncodingContainerProfile *cp;
  GstEncodingVideoProfile *vp;
  gchar *uri;
  GstBus *bus;

  g_setenv ("GES_GL_MODE", o->gl ? "1" : "0", TRUE);
  tl = ges_timeline_new ();
  vt = GES_TRACK (ges_video_track_new ());
  ges_timeline_add_track (tl, vt);
  caps = gst_caps_new_simple ("video/x-raw", "format", G_TYPE_STRING, "RGBA",
      "width", G_TYPE_INT, o->cw, "height", G_TYPE_INT, o->ch,
      "framerate", GST_TYPE_FRACTION, o->fps_n, o->fps_d, NULL);
  if (o->gl)
    gst_caps_set_features_simple (caps,
        gst_caps_features_new ("memory:GLMemory", NULL));
  ges_track_set_restriction_caps (vt, caps);
  gst_caps_unref (caps);

  layer = ges_timeline_append_layer (tl);
  if (o->wipe)
    ges_layer_set_auto_transition (layer, strcmp (o->wipe_mode, "explicit"));
  for (i = 0; i < o->clips->len; i++) {
    if (!add_clip (layer, g_ptr_array_index (o->clips, i), t, &d, o->effect))
      return FALSE;
    t += d;
    if (o->wipe && i < 1) {
      GstClockTime ov = (GstClockTime) (o->overlap * GST_SECOND);

      if (!strcmp (o->wipe_mode, "explicit")) {
        GESVideoStandardTransitionType vt;
        GESTransitionClip *tc;

        if (!parse_vtype (o->wipe, &vt)) {
          g_printerr ("unknown transition type %s\n", o->wipe);
          return FALSE;
        }
        /* the vtype is known before the transition is added */
        tc = ges_transition_clip_new (vt);
        ges_timeline_element_set_start (GES_TIMELINE_ELEMENT (tc), t - ov);
        ges_timeline_element_set_duration (GES_TIMELINE_ELEMENT (tc), ov);
        if (!ges_layer_add_clip (layer, GES_CLIP (tc)))
          g_printerr ("RESULT wipe transition clip not added\n");
      }
      t -= ov;
    }
  }
  if (o->overlays->len) {
    GESLayer *l2 = ges_timeline_append_layer (tl);
    GstClockTime t2 = 0;
    ges_layer_set_priority (layer, 1);
    ges_layer_set_priority (l2, 0);
    for (i = 0; i < o->overlays->len; i++) {
      GESClip *c = add_clip (l2, g_ptr_array_index (o->overlays, i), t2, &d,
          NULL);
      GList *els;
      if (!c)
        return FALSE;
      els = ges_clip_find_track_elements (c, NULL, GES_TRACK_TYPE_VIDEO,
          GES_TYPE_VIDEO_SOURCE);
      if (els)
        ges_timeline_element_set_child_properties (els->data, "alpha", 0.5,
            "width", o->cw / 2, "height", o->ch / 2, "posx", o->cw / 4,
            "posy", o->ch / 4, NULL);
      g_list_free_full (els, gst_object_unref);
      t2 += d;
    }
  }
  ges_timeline_commit_sync (tl);
  if (o->wipe && strcmp (o->wipe_mode, "explicit") &&
      strcmp (o->wipe_mode, "auto"))
    set_wipe_vtype (tl, o->wipe, TRUE);
  if (o->wipe && !strcmp (o->wipe_mode, "app-twice") && o->wipe2) {
    ges_timeline_commit_sync (tl);
    set_wipe_vtype (tl, o->wipe2, TRUE);
  }
  if (o->wipe)
    set_wipe_children (tl, o);
  ges_timeline_commit_sync (tl);
  g_setenv ("GES_GL_MODE", "0", TRUE);

  r.pipeline = GST_ELEMENT (ges_pipeline_new ());
  if (o->gl && o->filter) {
    GstElement *f = make_filter (o->pixfmt);
    if (!f) {
      g_printerr ("filter: cannot build\n");
      return FALSE;
    }
    gst_object_set_name (GST_OBJECT (f), "gcs-render-filter");
    if (o->tap_dir) {
      GstPad *sp = gst_element_get_static_pad (f, "sink");
      gst_pad_add_probe (sp, GST_PAD_PROBE_TYPE_BUFFER, tap_probe, o, NULL);
      gst_object_unref (sp);
    }
    g_object_set (r.pipeline, "render-video-filter", f, NULL);
  }
  ges_pipeline_set_timeline (GES_PIPELINE (r.pipeline), tl);

  if (!strcmp (o->container, "mp4"))
    caps = gst_caps_from_string ("video/quicktime,variant=iso");
  else
    caps = gst_caps_from_string ("video/x-matroska");
  cp = gst_encoding_container_profile_new ("c", NULL, caps, NULL);
  gst_caps_unref (caps);
  caps = gst_caps_from_string (!strcmp (o->codec, "h265") ? "video/x-h265" :
      "video/x-h264");
  if (o->profile)
    gst_caps_set_simple (caps, "profile", G_TYPE_STRING, o->profile, NULL);
  {
    GstCaps *rc = gst_caps_new_simple ("video/x-raw", "format", G_TYPE_STRING,
        o->pixfmt, "colorimetry", G_TYPE_STRING, "bt709", "interlace-mode",
        G_TYPE_STRING, "progressive", "width", G_TYPE_INT, o->ow, "height",
        G_TYPE_INT, o->oh, "framerate", GST_TYPE_FRACTION, o->fps_n, o->fps_d,
        NULL);
    if (o->ow != o->cw || o->oh != o->ch)
      gst_caps_set_simple (rc, "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1,
          NULL);
    vp = gst_encoding_video_profile_new (caps, NULL, rc, 0);
    gst_caps_unref (rc);
  }
  gst_caps_unref (caps);
  gst_encoding_profile_set_preset_name (GST_ENCODING_PROFILE (vp), o->encoder);
  if (o->props && *o->props) {
    GstElement *probe = gst_element_factory_make (o->encoder, NULL);
    GstStructure *s = gst_structure_new_empty ("application/x-gst-external-properties");
    gchar **kv = g_strsplit (o->props, ";", -1);
    for (gchar ** k = kv; probe && *k; k++) {
      gchar **p = g_strsplit (*k, "=", 2);
      GParamSpec *ps = p[0] && p[1] ?
          g_object_class_find_property (G_OBJECT_GET_CLASS (probe), p[0]) : NULL;
      if (ps) {
        GValue v = G_VALUE_INIT;
        g_value_init (&v, ps->value_type);
        if (gst_value_deserialize (&v, p[1]))
          gst_structure_set_value (s, p[0], &v);
        g_value_unset (&v);
      }
      g_strfreev (p);
    }
    g_strfreev (kv);
    if (probe)
      gst_object_unref (probe);
    gst_encoding_profile_set_element_properties (GST_ENCODING_PROFILE (vp), s);
  }
  gst_encoding_container_profile_add_profile (cp, GST_ENCODING_PROFILE (vp));
  uri = gst_filename_to_uri (o->out, NULL);
  if (!ges_pipeline_set_render_settings (GES_PIPELINE (r.pipeline), uri,
          GST_ENCODING_PROFILE (cp))) {
    g_printerr ("render settings refused\n");
    return FALSE;
  }
  g_free (uri);
  gst_encoding_profile_unref (cp);
  ges_pipeline_set_mode (GES_PIPELINE (r.pipeline), GES_PIPELINE_MODE_RENDER);

  r.loop = g_main_loop_new (NULL, FALSE);
  bus = gst_pipeline_get_bus (GST_PIPELINE (r.pipeline));
  gst_bus_add_watch (bus, bus_cb, &r);
  if (o->cancel_ms > 0)
    g_timeout_add (o->cancel_ms, cancel_cb, &r);
  if (o->late_type) {
    GstState st;

    gst_element_set_state (r.pipeline, GST_STATE_PAUSED);
    gst_element_get_state (r.pipeline, &st, NULL, 30 * GST_SECOND);
    g_print ("RESULT late: pipeline in %s\n", gst_element_state_get_name (st));
    set_wipe_vtype (tl, o->late_type, TRUE);
  }
  if (gst_element_set_state (r.pipeline, GST_STATE_PLAYING) ==
      GST_STATE_CHANGE_FAILURE) {
    g_print ("RESULT error state change failure\n");
  } else {
    g_main_loop_run (r.loop);
  }
  gst_bus_remove_watch (bus);
  gst_object_unref (bus);
  gst_element_set_state (r.pipeline, GST_STATE_NULL);
  gst_object_unref (r.pipeline);
  g_main_loop_unref (r.loop);
  g_print ("RESULT %s\n", r.eos ? "eos" : (r.ok ? "cancelled" : "failed"));
  return r.ok;
}

int
main (int argc, char **argv)
{
  Opts o = { 0 };
  gint i, ok = 1;

  gst_init (&argc, &argv);
  ges_init ();
  /* the patched libges uses gccwipe for its transitions when it is registered */
  if (!getenv ("RE_NO_GCCWIPE"))
    gst_gl_wipe_register ();
  o.clips = g_ptr_array_new ();
  o.overlays = g_ptr_array_new ();
  o.container = "mkv";
  o.codec = "h264";
  o.encoder = "x264enc";
  o.gl = TRUE;
  o.filter = TRUE;
  o.cw = 640;
  o.ch = 360;
  o.fps_n = 25;
  o.fps_d = 1;
  o.repeat = 1;
  o.wipe_mode = "app";
  o.overlap = 1.6;
  o.wipe_invert = -1;
  o.wipe_border = -1;
  o.tap_frames = g_hash_table_new (NULL, NULL);
  for (i = 1; i < argc; i++)
    if (!strcmp (argv[i], "--list-types")) {
      GEnumClass *k = g_type_class_ref (GES_VIDEO_STANDARD_TRANSITION_TYPE_TYPE);
      guint j;

      for (j = 0; j < k->n_values; j++)
        g_print ("TYPE %d %s\n", k->values[j].value, k->values[j].value_nick);
      return 0;
    }
  for (i = 1; i < argc; i++) {
    const gchar *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(n) (!strcmp (a, n) && v && ++i)
    if (ARG ("--clip"))
      g_ptr_array_add (o.clips, (gpointer) v);
    else if (ARG ("--overlay"))
      g_ptr_array_add (o.overlays, (gpointer) v);
    else if (ARG ("--effect"))
      o.effect = v;
    else if (ARG ("--gl"))
      o.gl = atoi (v);
    else if (!strcmp (a, "--no-filter"))
      o.filter = FALSE;
    else if (ARG ("--canvas"))
      parse_wh (v, &o.cw, &o.ch);
    else if (ARG ("--size"))
      parse_wh (v, &o.ow, &o.oh);
    else if (ARG ("--fps"))
      sscanf (v, "%d/%d", &o.fps_n, &o.fps_d);
    else if (ARG ("--container"))
      o.container = v;
    else if (ARG ("--codec"))
      o.codec = v;
    else if (ARG ("--encoder"))
      o.encoder = v;
    else if (ARG ("--pixfmt"))
      o.pixfmt = v;
    else if (ARG ("--profile"))
      o.profile = v;
    else if (ARG ("--props"))
      o.props = v;
    else if (ARG ("--out"))
      o.out = v;
    else if (ARG ("--tap"))
      o.tap_dir = v;
    else if (ARG ("--tap-frames")) {
      gchar **fr = g_strsplit (v, ",", -1);
      for (gchar ** f = fr; *f; f++)
        g_hash_table_add (o.tap_frames, GINT_TO_POINTER (atoi (*f)));
      g_strfreev (fr);
    } else if (ARG ("--cancel-ms"))
      o.cancel_ms = atoi (v);
    else if (ARG ("--repeat"))
      o.repeat = atoi (v);
    else if (ARG ("--wipe"))
      o.wipe = v;
    else if (ARG ("--late-type"))
      o.late_type = v;
    else if (ARG ("--wipe2"))
      o.wipe2 = v;
    else if (ARG ("--wipe-mode"))
      o.wipe_mode = v;
    else if (ARG ("--overlap"))
      o.overlap = g_ascii_strtod (v, NULL);
    else if (ARG ("--invert"))
      o.wipe_invert = atoi (v);
    else if (ARG ("--border"))
      o.wipe_border = atoi (v);
    else {
      g_printerr ("bad argument %s\n", a);
      return 2;
    }
  }
  if (!o.clips->len || !o.out)
    return 2;
  if (!o.ow) {
    o.ow = o.cw;
    o.oh = o.ch;
  }
  if (!o.pixfmt)
    o.pixfmt = !strcmp (o.encoder, "x264enc") ? "I420" : "NV12";
  if (!g_object_class_find_property (g_type_class_ref (GES_TYPE_PIPELINE),
          "render-video-filter"))
    g_print ("RESULT no-render-video-filter-property\n");
  {
    /* Like RenderEngine's normaliseEncoderRanks(): encodebin ignores
     * rank-NONE factories (the VA encoders), the preset name pins it */
    GstPluginFeature *f = gst_registry_lookup_feature (gst_registry_get (),
        o.encoder);
    if (f) {
      gst_plugin_feature_set_rank (f, GST_RANK_SECONDARY);
      gst_object_unref (f);
    }
  }
  for (i = 0; i < o.repeat; i++)
    if (!run_once (&o))
      ok = 0;
  ges_deinit ();
  gst_deinit ();
  return ok ? 0 : 1;
}
