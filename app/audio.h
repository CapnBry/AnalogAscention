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
/* Live sound: while `read` is set the thread takes 48 kHz mono samples from it every few ms (the engine's
 * aa_audio_read: the transmitter's sound as it comes with the picture) and plays them on both channels with the
 * device's buffer held near 15 ms (AA_AUDIO_LEAD_MS), so the sound stays with the picture; `trim` (may be NULL) is given
 * the rate trim in ppm that holds that level (the source's clock is the radio's, the device's the HDMI output's). The
 * device is set up again with short periods (5 ms) and the thread leaves the idle class (low real-time priority, any
 * core; about 250 short wakeups a second). audio_live(NULL, NULL): back to silence / audio_push as before. May be
 * called before audio_start and from any thread. */
void audio_live(int (*read)(int16_t *mono, int max), void (*trim)(double ppm));
/* (the live sound's counters: samples played, times the device ran dry and the write position was put ahead again,
 * samples dropped because too much was queued, the buffer level now in ms, the trim in ppm) */
void audio_live_stat(unsigned long long *played, unsigned long long *dry, unsigned long long *dropped, double *lead_ms, double *trim_ppm);
/* Stops the thread and closes the device. */
void audio_stop(void);
#endif
