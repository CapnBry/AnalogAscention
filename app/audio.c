// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The HDMI sound output (audio.h): digital silence, or what audio_push() gives, through the kernel's PCM interface.
//
// Kept out of the receiver's way: one thread in the idle scheduling class on cores 1-3 (like the menu), writing a
// period of 200 ms at a time, so about five wakeups a second. The device runs free: the kernel does not stop it when
// the thread is late (stop threshold = boundary) and fills what was played with silence itself (silence size =
// boundary), so a thread kept waiting by a busy box costs nothing but a moment of silence; the thread then moves its
// write position up to the playing one (FORWARD) before it writes again.
#define _GNU_SOURCE
#include "audio.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

#define RING 32768                                     // frames that can be pushed ahead (power of two)
static int16_t ring[RING * 2];
static volatile unsigned ring_w, ring_r;              // one writer (audio_push), one reader (the thread)
static struct { int fd; volatile int run; pthread_t th; unsigned period, buffer; int16_t *buf; } au = {.fd = -1};

static struct snd_interval *hw_iv(struct snd_pcm_hw_params *p, int k) { return &p->intervals[k - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL]; }
static struct snd_mask *hw_mk(struct snd_pcm_hw_params *p, int k) { return &p->masks[k - SNDRV_PCM_HW_PARAM_FIRST_MASK]; }
static void hw_any(struct snd_pcm_hw_params *p) {
    memset(p, 0, sizeof *p);
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_MASK; k <= SNDRV_PCM_HW_PARAM_LAST_MASK; k++) memset(hw_mk(p, k), 0xff, sizeof(struct snd_mask));
    for (int k = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; k <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; k++) { hw_iv(p, k)->min = 0; hw_iv(p, k)->max = UINT_MAX; }
    p->rmask = ~0u; p->info = ~0u;
}
static void hw_bit(struct snd_pcm_hw_params *p, int k, unsigned bit) { struct snd_mask *m = hw_mk(p, k); memset(m, 0, sizeof *m); m->bits[bit >> 5] = 1u << (bit & 31); }
static void hw_range(struct snd_pcm_hw_params *p, int k, unsigned lo, unsigned hi) { struct snd_interval *v = hw_iv(p, k); v->min = lo; v->max = hi; v->openmin = v->openmax = 0; v->integer = 1; }

// 48 kHz, 16 bit, stereo, interleaved; a period of 200 ms if the device takes it (else the nearest it offers of a
// few), four periods to the buffer if it can
static int set_hw(int fd, unsigned *period, unsigned *buffer) {
    static const unsigned want[] = {9600, 8192, 4800, 4096, 2048, 1024};
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
            struct snd_pcm_hw_params p; hw_any(&p);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
            hw_range(&p, SNDRV_PCM_HW_PARAM_CHANNELS, 2, 2);
            hw_range(&p, SNDRV_PCM_HW_PARAM_RATE, AUDIO_RATE, AUDIO_RATE);
            hw_range(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, want[i], want[i]);
            if (pass == 0) hw_range(&p, SNDRV_PCM_HW_PARAM_PERIODS, 4, 4); else hw_range(&p, SNDRV_PCM_HW_PARAM_PERIODS, 2, 16);
            if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) == 0) {
                *period = hw_iv(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min; *buffer = hw_iv(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
                return 0;
            }
        }
    return -1;
}
// free-running: never stopped for an underrun, played areas silenced by the kernel
static int set_sw(int fd, unsigned period, unsigned buffer) {
    struct snd_pcm_sw_params s; memset(&s, 0, sizeof s);
    s.avail_min = period; s.start_threshold = period; s.stop_threshold = buffer; s.period_step = 1;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &s)) return -1;          // (this one only tells the boundary)
    const snd_pcm_uframes_t b = s.boundary;
    memset(&s, 0, sizeof s);
    s.avail_min = period; s.start_threshold = period; s.period_step = 1;
    s.stop_threshold = b; s.silence_threshold = 0; s.silence_size = b;
    return ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &s);
}

static void *audio_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "aa-audio");
    { cpu_set_t set; CPU_ZERO(&set); CPU_SET(1, &set); CPU_SET(2, &set); CPU_SET(3, &set); pthread_setaffinity_np(pthread_self(), sizeof set, &set); }
    { struct sched_param sp; memset(&sp, 0, sizeof sp); pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp); }
    int errs = 0;
    while (au.run) {
        // the next period: what was pushed, the rest silence
        const unsigned have = __atomic_load_n(&ring_w, __ATOMIC_ACQUIRE) - ring_r, n = have < au.period ? have : au.period;
        for (unsigned i = 0; i < n; i++) { const unsigned k = (ring_r + i) & (RING - 1); au.buf[2 * i] = ring[2 * k]; au.buf[2 * i + 1] = ring[2 * k + 1]; }
        memset(au.buf + 2 * n, 0, 4 * (size_t)(au.period - n));
        __atomic_store_n(&ring_r, ring_r + n, __ATOMIC_RELEASE);
        // late (the box was busy): the device has been playing its own silence; write from where it plays now
        snd_pcm_sframes_t d = 0;
        if (ioctl(au.fd, SNDRV_PCM_IOCTL_DELAY, &d) == 0 && d < 0) { snd_pcm_uframes_t f = (snd_pcm_uframes_t)-d; ioctl(au.fd, SNDRV_PCM_IOCTL_FORWARD, &f); }
        struct snd_xferi x; memset(&x, 0, sizeof x); x.buf = au.buf; x.frames = au.period;
        if (ioctl(au.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0) { errs = 0; continue; }
        if (errno == EINTR) continue;
        // EBADFD: the stream was stopped under us (SETUP). Seen on the box at every display mode change (the HDMI
        // output's sound is re-set up with the new mode): prepared again, it starts with the next write.
        const int e = errno;
        if ((e == EPIPE || e == ESTRPIPE || e == EBADFD) && ioctl(au.fd, SNDRV_PCM_IOCTL_PREPARE) == 0) {
            static int said; if (e == EBADFD && !said) { said = 1; fprintf(stderr, "audio: the stream was stopped (a display mode change?): started again\n"); }
            errs = 0; continue;
        }
        if (++errs == 1) fprintf(stderr, "audio: write: %s\n", strerror(e));
        if (errs == 50) fprintf(stderr, "audio: still failing (%s); trying every 2 s\n", strerror(e));
        usleep(errs >= 50 ? 2000000 : 200000);
    }
    return NULL;
}

int audio_start(const char *dev) {
    if (!dev || !*dev || au.fd >= 0) return -1;
    // (not blocking on open: a device in use answers EBUSY instead of waiting)
    const int fd = open(dev, O_WRONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { fprintf(stderr, "audio: %s: %s: no HDMI sound\n", dev, strerror(errno)); return -1; }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
    unsigned period = 0, buffer = 0;
    if (set_hw(fd, &period, &buffer) || set_sw(fd, period, buffer) || ioctl(fd, SNDRV_PCM_IOCTL_PREPARE)) {
        fprintf(stderr, "audio: %s: the device does not take 48 kHz 16-bit stereo (%s): no HDMI sound\n", dev, strerror(errno));
        close(fd); return -1;
    }
    au.buf = calloc(2 * (size_t)period, sizeof(int16_t));
    if (!au.buf) { close(fd); return -1; }
    au.fd = fd; au.period = period; au.buffer = buffer; au.run = 1;
    // a buffer of silence first: the device starts with it and the thread then stays a buffer ahead
    for (unsigned w = 0; w + period <= buffer; w += period) { struct snd_xferi x; memset(&x, 0, sizeof x); x.buf = au.buf; x.frames = period; if (ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x)) break; }
    if (pthread_create(&au.th, NULL, audio_thread, NULL)) { au.run = 0; close(fd); au.fd = -1; free(au.buf); au.buf = NULL; return -1; }
    fprintf(stderr, "audio: %s: %d Hz stereo, period %u frames (%u ms), buffer %u frames: silence unless sound is pushed\n", dev, AUDIO_RATE, period, period * 1000 / AUDIO_RATE, buffer);
    return 0;
}

int audio_push(const int16_t *lr, int frames) {
    if (au.fd < 0 || frames <= 0) return 0;
    const unsigned w = ring_w, room = RING - (w - __atomic_load_n(&ring_r, __ATOMIC_ACQUIRE));
    const unsigned n = (unsigned)frames < room ? (unsigned)frames : room;
    for (unsigned i = 0; i < n; i++) { const unsigned k = (w + i) & (RING - 1); ring[2 * k] = lr[2 * i]; ring[2 * k + 1] = lr[2 * i + 1]; }
    __atomic_store_n(&ring_w, w + n, __ATOMIC_RELEASE);
    return (int)n;
}

void audio_stop(void) {
    if (au.fd < 0) return;
    au.run = 0;
    pthread_join(au.th, NULL);                         // (at most a period: the write it is in)
    ioctl(au.fd, SNDRV_PCM_IOCTL_DROP);
    close(au.fd); au.fd = -1;
    free(au.buf); au.buf = NULL;
}
