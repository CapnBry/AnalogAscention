// SPDX-License-Identifier: GPL-3.0-or-later
// Without signal: every mode (STATIC, BLACK, LAST PICTURE) must keep sending fields while there is no lock, or the
// application's engine watchdog (app/main.c, AA_FIELD_WD: no field for 5 s) ends the run. Two cases per mode:
//   cold: noise only from the start (never locked: nothing to keep)
//   lost: a picture (grey with a white left half) for 1.5 s, then noise (the tracker coasts through it for up to 5 s,
//         ARDSP_FADEMS, then loses the lock): fields must keep coming the whole time
// LAST PICTURE also: after the lock is lost, a restart of the acquisition (ardsp_retune: lock / DMA watchdog, the narrow
// filter's change) must keep the picture.
// Also reported, not checked: whether LAST PICTURE still shows the picture of before the noise at the end ("kept").
// Run by make apptest; argument: the noise's width in MHz (default 4.5)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ardsp.h"

static uint64_t nf; static double mean_l, mean_r;
static void on_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)pal; (void)line_us; (void)parity; (void)no;
    nf++;
    double l = 0, r = 0; int n = 0;
    for (int y = lines / 4; y < 3 * lines / 4; y++, n++)
        for (int x = 0; x < ARDSP_COLS / 2; x++) { l += luma[y * ARDSP_COLS + x]; r += luma[y * ARDSP_COLS + ARDSP_COLS / 2 + x]; }
    mean_l = l / (n * ARDSP_COLS / 2.0); mean_r = r / (n * ARDSP_COLS / 2.0);
}

static double NOISE = 4.5;
static const double fs = 8.4e6, H = 1.0 / (4.5e6 / 286);
static unsigned seed = 1;
static double rnd(void) { seed = seed * 1103515245u + 12345u; return ((seed >> 16) & 0x7fff) / 32768.0 - 0.5; }

// NTSC, monochrome: grey picture, white left half (v in MHz, sync tip highest, as colourbars.c)
static double video(double t) {
    const double g = 1.9, B0 = -1.09, kv = g / 40.0, frame = 525 * H;
    const double tf = fmod(t, frame), tl = fmod(tf, H); const int h = (int)(tf / (H / 2)); const double th = tf - h * (H / 2);
    const int v1 = h < 18, v2 = h >= 525 && h < 543, broad = (h >= 6 && h < 12) || (h >= 531 && h < 537);
    if (v1 || v2) return th < (broad ? H / 2 - 4.7e-6 : 2.3e-6) ? B0 + g : B0;
    if (!((h & 1) == 0 || tl >= H / 2)) return B0;
    if (tl < 4.7e-6) return B0 + g;
    const int hf = h < 525 ? h : h - 525, pic = hf >= 42 && hf < 520 && tl >= 10.9e-6 && tl < 62.0e-6;
    const double Y = pic ? (tl < 36.45e-6 ? 90 : 40) : 0;
    return B0 - kv * Y;
}

typedef struct { uint64_t f_sig, f_noise, hlost; int locked; double l_sig, r_sig, l_end, r_end, l_pre, r_pre; const char *why; } res_t;

// act at 7 s into the noise (after the 5 s coast and the lock's loss): 1 ardsp_retune
static res_t run(int mode, int hold_ms, double sig_s, double noise_s, int act) {
    nf = 0; mean_l = mean_r = -1;
    ardsp_t *d = ardsp_new(fs, on_field, NULL, NULL);
    ardsp_set_standard(d, 1); ardsp_set_nosignal(d, mode); ardsp_set_fade_hold(d, hold_ms);
    static ardsp_smp_t blk[4096]; int nb = 0; res_t r = {0};
    const long long n_sig = (long long)(sig_s * fs), n_all = (long long)((sig_s + noise_s) * fs), n_act = (long long)((sig_s + 7.0) * fs);
    for (long long k = 0; k < n_all; k++) {
        if (k == n_sig) { if (nb) ardsp_push_block(d, blk, nb); nb = 0; r.f_sig = nf; r.l_sig = mean_l; r.r_sig = mean_r; }
        if (act && k == n_act) {
            if (nb) ardsp_push_block(d, blk, nb);
            nb = 0; r.l_pre = mean_l; r.r_pre = mean_r;
            ardsp_retune(d);
        }
        const double t = k / fs;
        const double v = k < n_sig ? video(t) + 0.02 * rnd() : NOISE * rnd();   // noise: an empty channel
        ardsp_smp_t *o = &blk[nb++];
        o->vt = o->vv = ardsp_qv((float)v); o->cu = o->cv = 0; o->ok = 1; o->pc = 0;
        if (nb == 4096) { ardsp_push_block(d, blk, nb); nb = 0; }
    }
    if (nb) ardsp_push_block(d, blk, nb);
    r.f_noise = nf - r.f_sig; r.l_end = mean_l; r.r_end = mean_r;
    { ardsp_stats_t st; ardsp_stats(d, &st); r.hlost = st.hlost; r.locked = st.locked; r.why = st.lost_why; }
    ardsp_free(d);
    return r;
}

int main(int argc, char **argv) {
    if (argc > 1) NOISE = atof(argv[1]);
    static const char *const names[3] = {"STATIC", "BLACK", "LAST PICTURE"};
    const double noise_s = 9.0, want = noise_s * 59.94 * 0.8;   // at least 80 % of the field rate without signal
    int fail = 0;
    for (int mode = 0; mode < 3; mode++)
        for (int hold = 0; hold <= 1000; hold += 1000) {
            const res_t c = run(mode, hold, 0, noise_s, 0);
            const res_t l = run(mode, hold, 1.5, noise_s, 0);
            int ok = c.f_noise >= want && l.f_noise >= want && l.hlost >= 1;
            // BLACK: black at the end, both cases; LAST PICTURE never locked: black (nothing to keep)
            if (mode == 1) ok = ok && c.l_end < 20 && l.l_end < 20 && l.r_end < 20;
            if (mode == 2) ok = ok && c.l_end < 20 && c.r_end < 20;
            const int kept = l.l_end > l.r_end + 40 && fabs(l.l_end - l.l_sig) < 8 && fabs(l.r_end - l.r_sig) < 8;
            printf("%-12s hold %4d ms | cold: %4llu fields in %.0f s, end L/R %5.1f %5.1f | lost: %3llu fields locked (L/R %5.1f %5.1f), %4llu in %.0f s noise, end L/R %5.1f %5.1f | lost %llu (%s)%s | %s\n",
                   names[mode], hold, (unsigned long long)c.f_noise, noise_s, c.l_end, c.r_end,
                   (unsigned long long)l.f_sig, l.l_sig, l.r_sig, (unsigned long long)l.f_noise, noise_s, l.l_end, l.r_end, (unsigned long long)l.hlost, l.why ? l.why : "", mode == 2 ? (kept ? ", kept" : ", NOT kept") : "", ok ? "ok" : "FAIL");
            fail += !ok;
            if (mode == 2) {
                const res_t a = run(mode, hold, 1.5, noise_s, 1);
                const int ok_a = a.f_noise >= want && a.l_pre > 5 && fabs(a.l_end - a.l_pre) < 2 && fabs(a.r_end - a.r_pre) < 2;
                printf("%-12s hold %4d ms | lost, then a restart of the acquisition: L/R %5.1f %5.1f -> %5.1f %5.1f, %4llu fields | %s\n",
                       names[mode], hold, a.l_pre, a.r_pre, a.l_end, a.r_end, (unsigned long long)a.f_noise, ok_a ? "ok" : "FAIL");
                fail += !ok_a;
            }
        }
    printf("%d failed\n", fail);
    return fail != 0;
}
