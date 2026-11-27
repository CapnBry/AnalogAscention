// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* The HDMI sound output. AnalogAscention has no sound of its own (the analog receiver's sound carrier is not in the
 * radio's sample stream), but an HDMI output that carries no sound at all makes some sinks and capture devices play
 * noise. So the playback device is opened and fed digital silence; real sound can be pushed into the same stream.
 * Through the kernel's PCM interface directly (no ALSA library needed). Never essential: a missing or busy device
 * is one log line and nothing else. */
#ifndef AA_AUDIO_H
#define AA_AUDIO_H
#include <stdint.h>

#define AUDIO_RATE 48000                       /* frames a second; each frame two 16-bit samples (left, right) */

/* Opens the PCM playback device (e.g. "/dev/snd/pcmC0D0p"; NULL or "" = no sound) and starts a thread that keeps it
 * playing (idle class, cores 1-3, about five wakeups a second). 0 = playing, -1 = not available (logged). */
int  audio_start(const char *dev);
/* Interleaved stereo at AUDIO_RATE. Taken as far as there is room (about 0.4 s); returns the frames taken. Whatever
 * is not pushed in time is played as silence. */
int  audio_push(const int16_t *lr, int frames);
/* Stops the thread and closes the device. */
void audio_stop(void);
#endif
