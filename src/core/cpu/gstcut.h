/* GPU Cine Studio - the "Track Between" node of a clip's grade: a part of the
 * finished picture is shown once more, above the tracks over the clip.
 *
 *   clip ... grade ! (Flip, Rotate ...) ! gcccuttap ! ------------> mixer
 *                                            |  (same frame, no second decoder)
 *                                        gcccutsrc ---------------> mixer, above
 *
 * The grade (gccgradegraph / gcsgradegraph) hangs the part that was cut out on
 * its output buffer (GccCutMeta: an RGBA picture whose alpha is the node's
 * key). "gcccuttap", the clip's last effect, hands it with the frame's place in
 * time and on the canvas to the "gcccutsrc" of the same channel name.
 *
 * The two branches have to show the same frame. Both get the same seek event
 * from the mixer, so a frame counts only for the seek with that number: after
 * a seek the source never sees a frame from before it, whichever branch the
 * event reaches first. */
#ifndef GCC_CUT_H
#define GCC_CUT_H
#include <gst/gst.h>

G_BEGIN_DECLS

/* cut: transfer full; NULL takes it off. buf must be writable. */
void gcc_buffer_set_cut (GstBuffer * buf, GstBuffer * cut);
/* transfer none */
GstBuffer *gcc_buffer_get_cut (GstBuffer * buf);

gboolean gcc_cut_register (void);

/* gcccuttap elements running now; frames a source waited too long for */
gint gcc_cut_taps (void);
gint gcc_cut_misses (void);

G_END_DECLS
#endif
