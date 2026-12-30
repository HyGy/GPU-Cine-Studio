#ifndef GST_CS_VOICE_H
#define GST_CS_VOICE_H

#include <gst/gst.h>

G_BEGIN_DECLS

/* Registers "gcsvoice", the Clean Voice effect: it mixes the recording's cleaned sound (made
 * beforehand, core/CleanVoice.h) over the original.
 *   location     the cleaned sound: a WAV file, 16 bit, 48 kHz, 1 or 2 channels, that starts at
 *                media time 0. "" or a file that cannot be used: the sound goes through unchanged.
 *   strength     0..100, how much of the cleaned sound (controllable)
 *   time-offset  ns, the media time of stream time 0 (the clip's in-point) */
gboolean gst_cs_voice_register (void);

G_END_DECLS

#endif
