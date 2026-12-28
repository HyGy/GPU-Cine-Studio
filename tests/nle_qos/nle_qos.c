/* Lateness (QoS) events inside an nlecomposition.
 *
 * Each part ("stack") of a composition counts its running time from 0, the sink
 * from the start of the playback. nlecomposition has to take off the difference.
 * It took off 0: after a slow start every part thought it was later than it was
 * by all the time played before it, and threw its frames away to the end.
 *
 * Three clips of 1 s, played from 0.4 s. The sink sends one event per clip about
 * the frame it has just got; the clip has to be told that same frame's time.
 * exit 0: right in every clip, 1: wrong or error
 */
#include <gst/gst.h>

#define CLIPS 3
#define LATE (10 * GST_SECOND)

static GstClockTime g_told[CLIPS];      /* in the clip's own running time */
static GstClockTime g_want[CLIPS];
static gint g_seen[CLIPS];              /* frames the sink got from the clip */

static GstPadProbeReturn
clip_event (GstPad * pad, GstPadProbeInfo * info, gpointer n)
{
  GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);
  GstClockTime ts;
  GstClockTimeDiff diff;

  if (GST_EVENT_TYPE (ev) != GST_EVENT_QOS)
    return GST_PAD_PROBE_OK;
  gst_event_parse_qos (ev, NULL, NULL, &diff, &ts);
  if (diff == LATE)
    g_told[GPOINTER_TO_INT (n)] = ts;
  return GST_PAD_PROBE_DROP;
}

static GstPadProbeReturn
sink_buffer (GstPad * pad, GstPadProbeInfo * info, gpointer unused)
{
  GstClockTime pts = GST_BUFFER_PTS (GST_PAD_PROBE_INFO_BUFFER (info));
  gint n = pts / GST_SECOND;
  GstEvent *ev = gst_pad_get_sticky_event (pad, GST_EVENT_SEGMENT, 0);
  const GstSegment *seg;
  GstClockTime ts, first = n == 0 ? 400 * GST_MSECOND : n * GST_SECOND;

  if (n < CLIPS && ++g_seen[n] == 5 && ev) {
    gst_event_parse_segment (ev, &seg);
    ts = gst_segment_to_running_time (seg, GST_FORMAT_TIME, pts);
    g_want[n] = pts - first;
    gst_pad_push_event (pad, gst_event_new_qos (GST_QOS_TYPE_UNDERFLOW, 1.0, LATE, ts));
  }
  if (ev)
    gst_event_unref (ev);
  return GST_PAD_PROBE_OK;
}

/* The composition seeks in a thread of its own: gst_element_seek() returns, and
 * the pipeline may still be PAUSED, before the flush has reached the sink.
 * PLAYING asked for in between would be lost to that flush. */
static gboolean
wait_for_seek (GstElement * sink, GstClockTime to)
{
  GstPad *pad = gst_element_get_static_pad (sink, "sink");
  gint64 end = g_get_monotonic_time () + 10 * G_USEC_PER_SEC;
  gboolean there = FALSE;

  while (!there && g_get_monotonic_time () < end) {
    GstEvent *ev = gst_pad_get_sticky_event (pad, GST_EVENT_SEGMENT, 0);
    const GstSegment *seg;

    if (ev) {
      gst_event_parse_segment (ev, &seg);
      there = seg->time == to;
      gst_event_unref (ev);
    }
    if (!there)
      g_usleep (1000);
  }
  gst_object_unref (pad);
  return there;
}

static void
comp_pad (GstElement * comp, GstPad * pad, GstElement * sink)
{
  GstPad *s = gst_element_get_static_pad (sink, "sink");

  if (!gst_pad_is_linked (s))
    gst_pad_link (pad, s);
  gst_object_unref (s);
}

int
main (int argc, char **argv)
{
  GstElement *pipe, *comp, *sink;
  GstMessage *msg;
  GstBus *bus;
  GstPad *pad;
  gboolean done;
  gint i, bad = 0;

  gst_init (&argc, &argv);
  pipe = gst_pipeline_new (NULL);
  bus = gst_element_get_bus (pipe);
  comp = gst_element_factory_make ("nlecomposition", NULL);
  sink = gst_element_factory_make ("fakesink", NULL);
  if (!comp || !sink) {
    g_print ("FAIL: no nlecomposition\n");
    return 1;
  }
  g_object_set (sink, "sync", FALSE, "qos", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipe), comp, sink, NULL);

  for (i = 0; i < CLIPS; i++) {
    GstElement *clip = gst_element_factory_make ("nlesource", NULL);
    GstElement *src = gst_element_factory_make ("videotestsrc", NULL);

    g_told[i] = g_want[i] = GST_CLOCK_TIME_NONE;
    pad = gst_element_get_static_pad (src, "src");
    gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, clip_event, GINT_TO_POINTER (i), NULL);
    gst_object_unref (pad);
    gst_bin_add (GST_BIN (clip), src);
    g_object_set (clip, "start", i * GST_SECOND, "duration", (gint64) GST_SECOND,
        "inpoint", i * GST_SECOND, "priority", 1, NULL);
    gst_bin_add (GST_BIN (comp), clip);
  }
  g_signal_emit_by_name (comp, "commit", TRUE, &done);

  pad = gst_element_get_static_pad (comp, "src");
  if (pad) {
    comp_pad (comp, pad, sink);
    gst_object_unref (pad);
  }
  g_signal_connect (comp, "pad-added", G_CALLBACK (comp_pad), sink);

  gst_element_set_state (pipe, GST_STATE_PAUSED);
  gst_element_get_state (pipe, NULL, NULL, 10 * GST_SECOND);
  gst_element_seek_simple (pipe, GST_FORMAT_TIME, GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE, 400 * GST_MSECOND);
  if (!wait_for_seek (sink, 400 * GST_MSECOND)) {
    g_print ("FAIL: the seek did not reach the sink\n");
    bad++;
  }
  gst_element_get_state (pipe, NULL, NULL, 10 * GST_SECOND);
  pad = gst_element_get_static_pad (sink, "sink");
  gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER, sink_buffer, NULL, NULL);
  gst_object_unref (pad);

  gst_element_set_state (pipe, GST_STATE_PLAYING);
  msg = gst_bus_timed_pop_filtered (bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  if (!msg || GST_MESSAGE_TYPE (msg) != GST_MESSAGE_EOS) {
    g_print ("FAIL: %s\n", msg ? "error" : "did not play to the end");
    bad++;
  }
  g_clear_pointer (&msg, gst_message_unref);
  for (i = 0; i < CLIPS; i++) {
    gboolean ok = GST_CLOCK_TIME_IS_VALID (g_told[i]) && g_told[i] == g_want[i];

    g_print ("%s: clip %d, told %" GST_TIME_FORMAT ", its own time %" GST_TIME_FORMAT "\n", ok ? "PASS" : "FAIL",
        i + 1, GST_TIME_ARGS (g_told[i]), GST_TIME_ARGS (g_want[i]));
    bad += !ok;
  }
  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (bus);
  gst_object_unref (pipe);
  return bad != 0;
}
