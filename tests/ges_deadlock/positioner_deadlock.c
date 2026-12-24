/* Play / pause / seek on image clips whose size is keyframed.
 *
 * GstFramePositioner used to set its capsfilter's caps while it held its own
 * object lock. The notify that follows takes the lock of every parent bin; a
 * state change holds a bin's lock and takes the ones of its children: deadlock.
 *
 *   positioner_deadlock <picture.png> <rounds>
 * exit 0: all rounds done, 1: error, 3: hang (stacks on stdout when gdb exists)
 */
#include <ges/ges.h>
#include <gst/controller/controller.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#define LAYERS 6
#define HANG_SECONDS 10

static gint g_round;            /* atomic */
static gint g_frames;           /* atomic */

static gpointer
watchdog (gpointer unused)
{
  gint last = -1, same = 0;

  for (;;) {
    gint now = g_atomic_int_get (&g_round);

    same = now == last ? same + 1 : 0;
    last = now;
    if (same >= HANG_SECONDS) {
      gchar *cmd = g_strdup_printf ("gdb -p %d -batch -ex 'set pagination off' "
          "-ex 'thread apply all bt 45' 2>/dev/null", (int) getpid ());
      printf ("HANG in round %d\n", now);
      fflush (stdout);
      if (system (cmd) != 0)
        printf ("(no stacks: gdb failed)\n");
      fflush (stdout);
      _exit (3);
    }
    g_usleep (G_USEC_PER_SEC);
  }
  return NULL;
}

static void
keyframe (GESTrackElement * e, const gchar * prop, gdouble a, gdouble b)
{
  GstControlSource *cs = gst_interpolation_control_source_new ();

  g_object_set (cs, "mode", GST_INTERPOLATION_MODE_LINEAR, NULL);
  if (!ges_track_element_set_control_source (e, cs, prop, "direct-absolute"))
    g_error ("cannot bind %s", prop);
  gst_timed_value_control_source_set (GST_TIMED_VALUE_CONTROL_SOURCE (cs), 0, a);
  gst_timed_value_control_source_set (GST_TIMED_VALUE_CONTROL_SOURCE (cs),
      20 * GST_SECOND, b);
  gst_object_unref (cs);
}

static void
on_frame (GstElement * s, GstBuffer * b, GstPad * p, gpointer u)
{
  g_atomic_int_inc (&g_frames);
}

static gboolean
wait_for (GstBus * bus, GstMessageType type)
{
  GstMessage *m = gst_bus_timed_pop_filtered (bus, GST_CLOCK_TIME_NONE,
      type | GST_MESSAGE_ERROR);
  gboolean ok = GST_MESSAGE_TYPE (m) != GST_MESSAGE_ERROR;

  if (!ok) {
    GError *err = NULL;
    gst_message_parse_error (m, &err, NULL);
    printf ("ERROR: %s\n", err->message);
    g_error_free (err);
  }
  gst_message_unref (m);
  return ok;
}

int
main (int argc, char **argv)
{
  GESTimeline *tl;
  GESPipeline *pipe;
  GstElement *vs, *as;
  GstCaps *caps;
  GstBus *bus;
  GError *err = NULL;
  gchar *uri;
  GList *t;
  int i, rounds;
  gint64 slowest = 0;

  if (argc != 3)
    return 1;
  prctl (PR_SET_PTRACER, PR_SET_PTRACER_ANY, 0, 0, 0);
  gst_init (&argc, &argv);
  ges_init ();
  rounds = atoi (argv[2]);
  uri = gst_filename_to_uri (argv[1], NULL);

  tl = ges_timeline_new_audio_video ();
  caps = gst_caps_from_string ("video/x-raw,width=640,height=360,framerate=25/1");
  for (t = ges_timeline_get_tracks (tl); t; t = t->next)
    if (GES_IS_VIDEO_TRACK (t->data))
      ges_track_set_restriction_caps (t->data, caps);
  gst_caps_unref (caps);

  for (i = 0; i < LAYERS; i++) {
    GESLayer *layer = ges_timeline_append_layer (tl);
    GESAsset *asset = GES_ASSET (ges_uri_clip_asset_request_sync (uri, &err));
    GESClip *clip;
    GESTrackElement *e;

    if (!asset)
      g_error ("%s", err->message);
    clip = ges_layer_add_asset (layer, asset, 0, 0, 20 * GST_SECOND,
        GES_TRACK_TYPE_VIDEO);
    e = ges_clip_find_track_element (clip, NULL, GES_TYPE_VIDEO_SOURCE);
    ges_track_element_set_auto_clamp_control_sources (e, FALSE);
    keyframe (e, "fwidth", 200, 600);
    keyframe (e, "fheight", 100, 350);
    keyframe (e, "fposx", 0, 40);
    gst_object_unref (e);
  }
  ges_timeline_commit (tl);

  pipe = ges_pipeline_new ();
  vs = gst_element_factory_make ("fakesink", NULL);
  as = gst_element_factory_make ("fakesink", NULL);
  /* as fast as it goes: more keyframe updates per state change */
  g_object_set (vs, "sync", FALSE, "signal-handoffs", TRUE, NULL);
  g_signal_connect (vs, "handoff", G_CALLBACK (on_frame), NULL);
  g_object_set (as, "sync", FALSE, NULL);
  ges_pipeline_preview_set_video_sink (pipe, vs);
  ges_pipeline_preview_set_audio_sink (pipe, as);
  ges_pipeline_set_timeline (pipe, tl);
  ges_pipeline_set_mode (pipe, GES_PIPELINE_MODE_PREVIEW);
  bus = gst_element_get_bus (GST_ELEMENT (pipe));

  g_thread_new ("watchdog", watchdog, NULL);
  gst_element_set_state (GST_ELEMENT (pipe), GST_STATE_PAUSED);
  if (!wait_for (bus, GST_MESSAGE_ASYNC_DONE))
    return 1;

  for (i = 1; i <= rounds; i++) {
    gint64 t0 = g_get_monotonic_time ();

    g_atomic_int_set (&g_round, i);
    gst_element_seek_simple (GST_ELEMENT (pipe), GST_FORMAT_TIME,
        GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE,
        (1 + i % 5) * GST_SECOND);
    if (!wait_for (bus, GST_MESSAGE_ASYNC_DONE))
      return 1;
    gst_element_set_state (GST_ELEMENT (pipe), GST_STATE_PLAYING);
    g_usleep ((i % 7) * 1000);
    gst_element_set_state (GST_ELEMENT (pipe), GST_STATE_PAUSED);
    gst_element_get_state (GST_ELEMENT (pipe), NULL, NULL, GST_CLOCK_TIME_NONE);
    gst_bus_set_flushing (bus, TRUE);
    gst_bus_set_flushing (bus, FALSE);
    slowest = MAX (slowest, g_get_monotonic_time () - t0);
  }
  printf ("OK: %d rounds, %d frames, slowest round %d ms\n", rounds,
      g_atomic_int_get (&g_frames), (int) (slowest / 1000));
  if (g_atomic_int_get (&g_frames) < rounds)
    return 1;
  fflush (stdout);
  gst_element_set_state (GST_ELEMENT (pipe), GST_STATE_NULL);
  _exit (0);
}
