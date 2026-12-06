// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The HDMI sound output (audio.h): digital silence, or what audio_push() gives, through the kernel's PCM interface.
//
// Kept out of the receiver's way: one thread in the idle scheduling class on cores 1-3 (like the menu), writing a
// period of 200 ms at a time, so about five wakeups a second. The device runs free: the kernel does not stop it when
// the thread is late (stop threshold = boundary) and fills what was played with silence itself (silence size =
// boundary), so a thread kept waiting by a busy box costs nothing but a moment of silence; the thread then moves its
// write position up to the playing one (FORWARD) before it writes again.
//
// Live sound (audio_live): the same thread and device set up with 5 ms periods, see live_round below.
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
// live sound (audio_live): the source, and the thread's state for it
typedef int (*live_read_t)(int16_t *, int); typedef void (*live_trim_t)(double);
static live_read_t live_read; static live_trim_t live_trim;        // (atomic loads / stores)
static struct { int on; double lvl, trim; unsigned long long played, dry, dropped; } lv;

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
// (live: periods of 5 ms or the nearest offered, sixteen to the buffer if it can: the play position is then known to
// a period or better and the buffer never fills)
static int set_hw(int fd, unsigned *period, unsigned *buffer, int live) {
    static const unsigned want_idle[] = {9600, 8192, 4800, 4096, 2048, 1024}, want_live[] = {240, 256, 480, 512, 960, 1024};
    const unsigned *want = live ? want_live : want_idle, np = live ? 16 : 4;
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < 6; i++) {
            struct snd_pcm_hw_params p; hw_any(&p);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
            hw_bit(&p, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
            hw_range(&p, SNDRV_PCM_HW_PARAM_CHANNELS, 2, 2);
            hw_range(&p, SNDRV_PCM_HW_PARAM_RATE, AUDIO_RATE, AUDIO_RATE);
            hw_range(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, want[i], want[i]);
            if (pass == 0) hw_range(&p, SNDRV_PCM_HW_PARAM_PERIODS, np, np); else hw_range(&p, SNDRV_PCM_HW_PARAM_PERIODS, 2, 32);
            if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &p) == 0) {
                *period = hw_iv(&p, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min; *buffer = hw_iv(&p, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
                return 0;
            }
        }
    return -1;
}
// free-running: never stopped for an underrun, played areas silenced by the kernel
static int set_sw(int fd, unsigned period, unsigned buffer, int live) {
    struct snd_pcm_sw_params s; memset(&s, 0, sizeof s);
    s.avail_min = period; s.start_threshold = period; s.stop_threshold = buffer; s.period_step = 1;
    if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &s)) return -1;          // (this one only tells the boundary)
    const snd_pcm_uframes_t b = s.boundary;
    memset(&s, 0, sizeof s);
    s.avail_min = live ? 1 : period; s.start_threshold = live ? 1 : period; s.period_step = 1;   // (live: started by the first write, however short)
    s.stop_threshold = b; s.silence_threshold = 0; s.silence_size = b;
    return ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &s);
}

// ---- live sound
// The device set up for live sound or back for silence (the thread's own call, between two writes): stopped, its
// parameters let go and set again, a first stretch of silence so that it runs. 0 = done; -1 = the device did not take
// it (it is then left set up the other way if that still works).
static int reconfig(int live) {
    ioctl(au.fd, SNDRV_PCM_IOCTL_DROP); ioctl(au.fd, SNDRV_PCM_IOCTL_HW_FREE);
    unsigned period = 0, buffer = 0;
    if (set_hw(au.fd, &period, &buffer, live) || set_sw(au.fd, period, buffer, live) || ioctl(au.fd, SNDRV_PCM_IOCTL_PREPARE)) return -1;
    int16_t *nb = calloc(2 * (size_t)(period > 1024 ? period : 1024), sizeof(int16_t)); if (!nb) return -1;
    free(au.buf); au.buf = nb; au.period = period; au.buffer = buffer;
    if (live) { struct snd_xferi x; memset(&x, 0, sizeof x); x.buf = au.buf; x.frames = period; ioctl(au.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x); }
    else for (unsigned w = 0; w + period <= buffer; w += period) { struct snd_xferi x; memset(&x, 0, sizeof x); x.buf = au.buf; x.frames = period; if (ioctl(au.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x)) break; }
    return 0;
}
static void live_sched(int live) {
    cpu_set_t set; CPU_ZERO(&set); if (live) CPU_SET(0, &set); CPU_SET(1, &set); CPU_SET(2, &set); CPU_SET(3, &set); pthread_setaffinity_np(pthread_self(), sizeof set, &set);
    struct sched_param sp; memset(&sp, 0, sizeof sp);
    // (live: real-time priority 1, ahead of the demodulator's threads: 5-8 % of a core in rounds of ~0.3 ms. As an
    // ordinary thread (AA_AUDIO_RT=0) it waited over 10 ms for a core again and again on the box with DMA running -
    // the buffer ran dry 20 times a second, a third of the sound was passed over; measured 2026-12-06)
    if (live && !(getenv("AA_AUDIO_RT") && !atoi(getenv("AA_AUDIO_RT")))) { sp.sched_priority = 1; if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp)) { sp.sched_priority = 0; pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp); } }
    else if (live) pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    else pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp);
}
// One round of live sound: what the source has (at most ~21 ms), written `lead` frames ahead of the play position. The
// device runs free (it plays its own silence when nothing was written): if the play position has passed the write
// position, the write position is put `lead` ahead of it again; if far too much is queued (the source ran fast for a
// while), this round's samples are dropped. The level (queued frames after the write, smoothed over ~1 s) against
// `lead` gives the source's rate trim: 2 ppm a frame, so 5 ms off pull at 480 ppm (the level settles with a time constant of ~10 s).
static int live_round(live_read_t rd, int *errs) {
    static int16_t mono[1024];
    static int lead = -1; if (lead < 0) { const char *e = getenv("AA_AUDIO_LEAD_MS"); lead = (e && atoi(e) >= 2 && atoi(e) <= 200 ? atoi(e) : 15) * AUDIO_RATE / 1000; }
    const int n = rd(mono, 1024);
    if (n <= 0) return 0;
    snd_pcm_sframes_t d = 0;
    if (ioctl(au.fd, SNDRV_PCM_IOCTL_DELAY, &d)) d = 0;
    const long maxq = (long)au.buffer - 1024 - 64 < 4L * lead ? (long)au.buffer - 1024 - 64 : 4L * lead;
    if (d < 0) { snd_pcm_uframes_t f = (snd_pcm_uframes_t)(-d + lead); ioctl(au.fd, SNDRV_PCM_IOCTL_FORWARD, &f); lv.dry++; lv.lvl = lead; d = lead; }
    else if (d > maxq) { lv.dropped += (unsigned long long)n; return 0; }
    for (int i = 0; i < n; i++) au.buf[2 * i] = au.buf[2 * i + 1] = mono[i];
    struct snd_xferi x; memset(&x, 0, sizeof x); x.buf = au.buf; x.frames = (snd_pcm_uframes_t)n;
    if (ioctl(au.fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x)) {
        const int e = errno;
        if (e == EINTR) return 0;
        if ((e == EPIPE || e == ESTRPIPE || e == EBADFD) && ioctl(au.fd, SNDRV_PCM_IOCTL_PREPARE) == 0) return 0;   // (a display mode change: started again by the next write)
        if (++*errs == 1) fprintf(stderr, "audio: live write: %s\n", strerror(e));
        return -1;
    }
    *errs = 0; lv.played += (unsigned long long)n;
    lv.lvl += ((double)(d + n) - lv.lvl) / 250.0;
    lv.trim = 2.0 * (lv.lvl - (double)lead);
    live_trim_t tr = __atomic_load_n(&live_trim, __ATOMIC_ACQUIRE); if (tr) tr(lv.trim);
    return n;
}

static void *audio_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "aa-audio");
    live_sched(0);
    int errs = 0;
    while (au.run) {
        // live sound asked or ended: the device set up for it (or back), then rounds of 4 ms
        live_read_t rd = __atomic_load_n(&live_read, __ATOMIC_ACQUIRE);
        if ((rd != NULL) != lv.on) {
            const int want = rd != NULL;
            if (reconfig(want) == 0) {
                lv.on = want; lv.lvl = 0; lv.trim = 0; live_sched(want);
                fprintf(stderr, "audio: %s: period %u frames (%.1f ms), buffer %u frames\n", want ? "live sound" : "silence again", au.period, au.period * 1000.0 / AUDIO_RATE, au.buffer);
            } else {
                fprintf(stderr, "audio: the device does not take the %s set-up (%s)%s\n", want ? "live sound's" : "silence", strerror(errno), want ? ": no live sound" : "");
                if (want) { __atomic_store_n(&live_read, NULL, __ATOMIC_RELEASE); if (reconfig(0)) { usleep(2000000); } }
                else usleep(2000000);
                continue;
            }
        }
        if (lv.on) { if (live_round(rd, &errs) < 0) usleep(200000); else usleep(4000); continue; }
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
    if (set_hw(fd, &period, &buffer, 0) || set_sw(fd, period, buffer, 0) || ioctl(fd, SNDRV_PCM_IOCTL_PREPARE)) {
        fprintf(stderr, "audio: %s: the device does not take 48 kHz 16-bit stereo (%s): no HDMI sound\n", dev, strerror(errno));
        close(fd); return -1;
    }
    au.buf = calloc(2 * (size_t)(period > 1024 ? period : 1024), sizeof(int16_t));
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

void audio_live(int (*read)(int16_t *mono, int max), void (*trim)(double ppm)) {
    __atomic_store_n(&live_trim, read ? trim : NULL, __ATOMIC_RELEASE); __atomic_store_n(&live_read, read, __ATOMIC_RELEASE);
}
void audio_live_stat(unsigned long long *played, unsigned long long *dry, unsigned long long *dropped, double *lead_ms, double *trim_ppm) {
    *played = lv.played; *dry = lv.dry; *dropped = lv.dropped; *lead_ms = lv.lvl * 1000.0 / AUDIO_RATE; *trim_ppm = lv.trim;
}

void audio_stop(void) {
    if (au.fd < 0) return;
    au.run = 0;
    pthread_join(au.th, NULL);                         // (at most a period: the write it is in)
    ioctl(au.fd, SNDRV_PCM_IOCTL_DROP);
    close(au.fd); au.fd = -1;
    free(au.buf); au.buf = NULL; lv.on = 0;
}
