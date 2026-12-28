/* The audio output is asked for its formats while it is taken down and brought
 * up again (patches/pulse-teardown.patch). Without the patch PulseAudio aborts
 * the program: "Assertion 'm' failed", pa_threaded_mainloop_lock(). Silent. */
#include <gst/gst.h>

static gint stop;

static gpointer ask(gpointer pad)
{
    guint n = 0;
    while (!g_atomic_int_get(&stop)) {
        GstCaps *caps = gst_pad_query_caps(GST_PAD(pad), NULL);
        gst_caps_unref(caps);
        n++;
    }
    return GUINT_TO_POINTER(n);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    GstElement *sink = gst_element_factory_make("pulsesink", NULL);
    if (!sink) { g_printerr("no pulsesink\n"); return 2; }
    GstPad *pad = gst_element_get_static_pad(sink, "sink");
    if (gst_element_set_state(sink, GST_STATE_READY) == GST_STATE_CHANGE_FAILURE) { g_printerr("no sound server\n"); return 2; }
    GThread *t[2];
    for (int i = 0; i < 2; i++) t[i] = g_thread_new("ask", ask, pad);
    const gint64 end = g_get_monotonic_time() + 4 * G_USEC_PER_SEC;
    guint rounds = 0, asked = 0;
    while (g_get_monotonic_time() < end) {
        gst_element_set_state(sink, GST_STATE_NULL);
        gst_element_set_state(sink, GST_STATE_READY);
        rounds++;
    }
    g_atomic_int_set(&stop, 1);
    for (int i = 0; i < 2; i++) asked += GPOINTER_TO_UINT(g_thread_join(t[i]));
    gst_element_set_state(sink, GST_STATE_NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    g_print("%u times down and up, asked %u times\n", rounds, asked);
    return rounds > 10 && asked > 10 ? 0 : 1;
}
