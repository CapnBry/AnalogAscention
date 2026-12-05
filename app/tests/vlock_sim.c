// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The display lock (app/vlock.c, the code the receiver runs) against a model of the display and the camera, on the
// PC; and the lock as it was before 2026-11-27 (ported below as old_step) for comparison.
//   cc -O2 -o vlock_sim app/tests/vlock_sim.c -lm && ./vlock_sim          (make apptest)
// Display model: a frame is (the register's lines) x the line time; a write lands in the frame being scanned out (the
// VOP2's immediate bit: the step runs 0.15 .. 0.25 ms after the vblank, in the first half). Camera: fields every F,
// each reference late by a Gaussian of 0.3 ms (the pipeline's jitter, measured sd ~0.3 ms) and 0.5 % of them 2 ms
// late (worker outliers). Faults: the register's writes ignored, or only lengthening ignored; an old-loop camera
// period estimate started wrong. Reported: when the true phase error last left 0.5 ms (pull-in), then over the last
// 30 s of 60: mean and p99 |error| (true, no jitter), the lines used, writes a second, and the state at the end.
#include "../vlock.c"
#include <stdio.h>

// ---- the display's frame length register, as the board hook writes it
static int reg_total, reg_vtotal, fault;            // fault: 1 = writes ignored, 2 = lengthening ignored
static int hw_open(int c) { (void)c; return 0; }
static int hw_take(int vtotal, int vs) { (void)vs; reg_vtotal = vtotal; reg_total = vtotal; return 0; }
static void hw_set(int total) { if (fault == 1 || (fault == 2 && total > reg_vtotal)) return; reg_total = total; }
static void hw_restore(void) { reg_total = reg_vtotal; }
static const aa_frame_length_t hw = {hw_open, hw_take, hw_set, hw_restore};
static int quiet_log;
static void logf_(const char *s) { if (!quiet_log) printf("      | %s\n", s); }

// ---- random
static uint64_t rs = 88172645463325252ull;
static double urand(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (double)(rs >> 11) / 9007199254740992.0; }
static double grand(void) { double u = urand(), v = urand(); if (u < 1e-12) u = 1e-12; return sqrt(-2 * log(u)) * cos(6.283185307179586 * v); }

// ---- the lock before 2026-11-27 (app/main.c vl_step), same inputs
typedef struct { int64_t ref[128]; unsigned w, r; int64_t err[15]; int nerr, d; double I, Fh, e_med; } old_t;
static void old_step(old_t *o, const vlk_mode_t *m, double margin_flip, double lead, double margin, int kind, int pal, int64_t v0, int64_t now) {
    const double Lt = m->htotal * 1e6 / m->clock_khz, Pm = m->vtotal * Lt;
    const unsigned w = o->w;
    const double A = (m->vtotal - m->vsync_start + m->dst_y) * Lt;
    for (; o->r != w; o->r++) {
        const int64_t t = o->ref[o->r % 128];
        const double vw = kind == 0 ? (double)t + margin - A : (double)t + margin_flip + lead;
        double e = fmod(vw - (double)v0, Pm); if (e >= Pm / 2) e -= Pm; if (e < -Pm / 2) e += Pm;
        if (o->nerr < 15) o->err[o->nerr++] = (int64_t)e; else { memmove(o->err, o->err + 1, 14 * sizeof o->err[0]); o->err[14] = (int64_t)e; }
    }
    {
        int n = 0; double F0 = pal ? 20.0e6 : 16.6834e6, sx = 0, sy = 0, sxx = 0, sxy = 0; int64_t t0 = 0;
        for (unsigned k = 1; k <= 128 && k <= w; k++) {
            const int64_t t = o->ref[(w - k) % 128];
            if (k == 1) t0 = t;
            if (t0 - t > 2000000000 || t > t0) break;
            const double x = round((double)(t0 - t) / (o->Fh > 0 ? o->Fh : F0)); const double y = (double)(t0 - t);
            sx += x; sy += y; sxx += x * x; sxy += x * y; n++;
        }
        if (n >= 30) { const double den = n * sxx - sx * sx; if (den > 0) { const double F = (n * sxy - sx * sy) / den; if (F > 0.9 * F0 && F < 1.1 * F0) o->Fh = F; } }
    }
    if (o->nerr < 8 || o->Fh <= 0) return;
    int64_t s[15]; memcpy(s, o->err, sizeof(int64_t) * (size_t)o->nerr);
    for (int a = 1; a < o->nerr; a++) for (int b = a; b > 0 && s[b] < s[b - 1]; b--) { const int64_t x = s[b]; s[b] = s[b - 1]; s[b - 1] = x; }
    const double e = (double)s[o->nerr / 2]; o->e_med = e;
    const double base = (o->Fh - Pm) / Lt;
    if (fabs(e) < 2e6) { o->I += 0.002 * e / Lt; if (o->I > 2) o->I = 2; if (o->I < -2) o->I = -2; }
    const int maxl = 3, maxs = (int)(0.005 * m->vtotal) < maxl ? (int)(0.005 * m->vtotal) : maxl;
    long d = lround(base + 0.1 * e / Lt + o->I); if (d > maxl) d = maxl; if (d < -maxs) d = -maxs;
    if (d != o->d && (double)(now - v0) < Pm / 2) { hw_set(m->vtotal + (int)d); o->d = (int)d; }
}

typedef struct { const char *name; int clock, htotal, vtotal, vss, vse; double cam_us; int kind, pal, fault, old; double fh0_us, snow_s, chan_s; } scen_t;
// the screen's view (2026-12-05 evening): frames whose length differs from the one before, the largest such step, the
// largest distance from the mode's frame, over the whole run (pull-ins included); the picture's start and every channel
// change (chan_s: every chan_s seconds the picture is lost for chan_gap and comes back at another phase)
static int sim_style = -1, sim_span_pull = 0; static double chan_gap = 0.3;
static FILE *trace;                                  // (a frame-by-frame trace of one run, for a look)
static long scr_changes, scr_frames; static int scr_maxstep, scr_maxd; static double scr_e_sum; static long scr_e_n, scr_ok_frames;
static double last_fh, last_e;                      // (the last run's camera period estimate and phase error)
// the margin (vlock.c): off in the runs above (their error is against the fixed margins); jit_model 1 / 2: the
// standard path's / DMA wide's lateness as measured on the box (2026-12-05: p99.9 1.4 / 2.6 .. 3.6 ms), misses: flip
// fields complete after their commit deadline (in the last half of the run)
static int adapt_on, jit_model; static long n_miss, n_fld; static double last_margin, last_q;
static int cmpd(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static double run(const scen_t *s, double secs) {
    static vlock_t v; vlk_setup(&v, &hw, logf_); v.adapt = adapt_on;
    if (sim_style >= 0) v.style = sim_style;
    if (sim_span_pull > 0) v.span_pull = sim_span_pull;
    scr_changes = scr_frames = scr_e_n = scr_ok_frames = 0; scr_maxstep = scr_maxd = 0; scr_e_sum = 0; int reg_prev = s->vtotal;
    double tn = 0, tc = s->chan_s > 0 ? 1e9 + s->snow_s * 1e9 + s->chan_s * 1e9 : 1e300, gap_end = 0;
    const vlk_mode_t m = {s->clock, s->htotal, s->vtotal, s->vss, s->vse, 0};
    vlk_set_mode(&v, &m);
    old_t o; memset(&o, 0, sizeof o); if (s->fh0_us > 0) o.Fh = s->fh0_us * 1e3;
    fault = s->fault; reg_vtotal = s->vtotal; reg_total = s->vtotal; if (s->old) hw_take(s->vtotal, s->vse - s->vss);
    const double Lt = s->htotal * 1e6 / s->clock, F = s->cam_us * 1e3;
    const int N = (int)lround(F / (s->vtotal * Lt)) < 1 ? 1 : (int)lround(F / (s->vtotal * Lt)), Ns = N;
    // the first vblank; the camera's phase against it: random. With snow_s: the free-running snow (60.054 Hz) first,
    // then the picture locks at a phase of its own (the lock is wanted from then on, as with AA_VSYNC_LOCK=1)
    const double tsw = 1e9 + s->snow_s * 1e9, Fsnow = 1e9 / 60.054;
    double tv = 1e9, tfield0 = tsw + (0.2 + 0.6 * urand()) * F, tsnow0 = 1e9 + urand() * Fsnow;
    long j = 0, js = 0; int64_t prev_step = 0;
    double last_out = -1; int nst = 0; static double est[20000]; long nwr = 0, wr0 = 0; int dmin = 99, dmax = -99, d_prev = 0; uint32_t seq = 0;
    double tvp = 0; n_miss = n_fld = 0; tn = tfield0;
    const double lead = 700e3, mflip = 1800e3, mlow = 1300e3, A = (s->vtotal - s->vss) * Lt;
    while (tv < 1e9 + secs * 1e9) {
        const int64_t now = (int64_t)(tv + 150e3 + 100e3 * urand());
        int64_t refs[8]; int nr = 0;
        for (;;) {                                    // (the snow's fields before the picture)
            const double ts = tsnow0 + js * Fsnow + 0.3e6 * grand();
            if (ts >= tsw - 2e6 || ts > (double)now) break;
            if (ts > (double)prev_step && nr < 8) refs[nr++] = (int64_t)ts;
            js++;
        }
        if (s->chan_s > 0 && tv >= tc) { gap_end = tc + chan_gap * 1e9; tn = gap_end + urand() * F; tc += s->chan_s * 1e9; }
        for (;;) {                                    // the references that came since the last step
            double tj = s->chan_s > 0 ? tn : tfield0 + j * F, jit;
            if (jit_model == 1) { jit = 0.25e6 * grand(); if (urand() < 0.004) jit += 0.5e6 + 0.7e6 * urand(); }
            else if (jit_model == 2) { jit = 0.35e6 * grand(); if (urand() < 0.015) jit += 1.5e6 + 2.5e6 * urand(); }
            else { jit = 0.3e6 * grand(); if (urand() < 0.005) jit += 2e6; }
            if (jit < -0.6e6) jit = -0.6e6;
            if (tj + jit > (double)now) break;
            if (s->kind == 1 && tj >= tsw && tv >= 1e9 + secs / 2 * 1e9) {   // (missed: complete after its vblank's deadline)
                const double nx = tj > tv ? tv + reg_total * Lt : tj > tvp ? tv : tvp;
                n_fld++; n_miss += tj + jit > nx - lead;
            }
            if (tj + jit > (double)prev_step && nr < 8) refs[nr++] = (int64_t)(tj + jit);
            j++; tn += F;
        }
        prev_step = now;
        // true phase: the wanted vblank instants recur every F / N
        const double tph = s->chan_s > 0 ? tn : tfield0;
        const double vw = s->kind == 1 ? tph + mflip + lead : tph + mlow - A, Fs = F / Ns;
        double et = fmod(vw - tv, Fs); if (et >= Fs / 2) et -= Fs; if (et < -Fs / 2) et += Fs;
        if (s->old) {
            for (int i = 0; i < nr; i++) { o.ref[o.w % 128] = refs[i]; o.w++; }
            if (tv >= tsw) old_step(&o, &m, mflip, lead, mlow, s->kind, s->pal, (int64_t)tv, now);
            else o.r = o.w;
            if (o.d != d_prev) { nwr++; d_prev = o.d; }
        } else {
            const vlk_in_t in = {seq, (int64_t)tv, now, refs, nr, s->kind, tv >= tsw && tv >= gap_end + 0.1e9, s->pal};
            vlk_step(&v, &in);
            nwr = (long)v.writes;
        }
        const int dnow = s->old ? o.d : v.d;
        if (fabs(et) > 0.5e6) last_out = tv;
        if (tv >= 1e9 + (secs - 30) * 1e9) { if (nst < 20000) est[nst++] = fabs(et); if (dnow < dmin) dmin = dnow; if (dnow > dmax) dmax = dnow; }
        else wr0 = nwr;
        if (tv >= tsw) {
            scr_frames++;
            if (reg_total != reg_prev) { scr_changes++; if (abs(reg_total - reg_prev) > scr_maxstep) scr_maxstep = abs(reg_total - reg_prev); }
            if (abs(reg_total - s->vtotal) > scr_maxd) scr_maxd = abs(reg_total - s->vtotal);
            if (tv >= gap_end + 0.1e9) { scr_e_sum += et; scr_e_n++; if (fabs(et) < 0.5e6) scr_ok_frames++; }
        }
        reg_prev = reg_total;
        if (trace && !s->old) fprintf(trace, "%.4f %d %.1f %.1f %d %d %.3f %.1f %d\n", (tv - 1e9) / 1e9, reg_total - s->vtotal, et / 1e3, v.e_med / 1e3, v.state, v.fix, v.I / Lt, v.es / 1e3, tv >= gap_end + 0.1e9);
        tvp = tv; tv += reg_total * Lt; seq++;
    }
    last_margin = s->kind == 1 ? v.margin_flip_ns : v.margin_ns; last_q = v.late_q;
    qsort(est, (size_t)nst, sizeof est[0], cmpd);
    double mean = 0; for (int i = 0; i < nst; i++) mean += est[i]; mean /= nst ? nst : 1;
    const double pin = last_out < tsw ? 0 : (last_out - tsw) / 1e9;
    last_fh = s->old ? o.Fh : v.Fh; last_e = s->old ? o.e_med : v.e_med;
    if (s->name[0] == '-') return pin > secs - s->snow_s - 30 ? -1 : pin;      // (quiet: for the counts below)
    char pbuf[32]; if (pin > secs - s->snow_s - 30) snprintf(pbuf, sizeof pbuf, "never"); else snprintf(pbuf, sizeof pbuf, "%.1f s", pin);
    printf("  %-44s pull-in %-6s |e| mean %5.2f ms p99 %5.2f ms, lines %+d..%+d, %4.1f writes/s, %s%s",
           s->name, pbuf, mean / 1e6, nst ? est[nst * 99 / 100] / 1e6 : 0, dmin, dmax, (nwr - wr0) / 30.0, s->old ? "" : "state ", s->old ? "" : vlk_state_name(&v));
    if (s->old) printf("e_med %+.2f ms, camera field %.1f us", o.e_med / 1e6, o.Fh / 1e3);
    else printf(", camera field %.1f us, %d refresh%s a field", v.Fh / 1e3, v.N, v.N > 1 ? "es" : "");
    printf("\n");
    return pin;
}
// how often a lock that starts on the snow -> picture change (2 s of 60.054 Hz snow refs, then a phase jump) never pulls in
static void count_runs(const char *what, scen_t s, int runs) {
    int never = 0; double worst = 0; char nm[64]; snprintf(nm, sizeof nm, "-%s", what); s.name = nm;
    char bad[256] = ""; size_t bl = 0;
    for (int k = 0; k < runs; k++) {
        const double p = run(&s, 45);
        if (p < 0) { never++; if (bl < sizeof bad - 64) bl += (size_t)snprintf(bad + bl, sizeof bad - bl, " (error %+.2f ms, camera field %.1f us)", last_e / 1e6, last_fh / 1e3); }
        else if (p > worst) worst = p;
    }
    printf("  %-44s %d of %d runs never in step%s; slowest pull-in of the others %.1f s\n", what, never, runs, bad, worst);
}
int main(void) {
    const double cam = 16682.3, pal = 20000.0;
    const scen_t sc[] = {
        // name                                        clock   htot vtot  vss   vse  camera kind pal fault old fh0
        {"720p59.94 flip (display slower)",            74176, 1650, 750,  725,  730, cam,   1,   0,  0,   0,  0, 0, 0},
        {"720p59.94 lowest delay",                     74176, 1650, 750,  725,  730, cam,   0,   0,  0,   0,  0, 0, 0},
        {"720p60 flip (display faster)",               74250, 1650, 750,  725,  730, cam,   1,   0,  0,   0,  0, 0, 0},
        {"1080p59.94 flip",                           148352, 2200, 1125, 1084, 1089, cam,  1,   0,  0,   0,  0, 0, 0},
        {"1080p60 flip (faster, +1.1 lines)",         148500, 2200, 1125, 1084, 1089, cam,  1,   0,  0,   0,  0, 0, 0},
        {"1080p60 lowest delay",                      148500, 2200, 1125, 1084, 1089, cam,  0,   0,  0,   0,  0, 0, 0},
        {"1080p120 flip (2 refreshes a field)",       297000, 2200, 1125, 1084, 1089, cam,  1,   0,  0,   0,  0, 0, 0},
        {"1080p120 lowest delay (refused)",           297000, 2200, 1125, 1084, 1089, cam,  0,   0,  0,   0,  0, 0, 0},
        {"1440p59.951 flip (display faster)",         241500, 2720, 1481, 1443, 1448, cam,  1,   0,  0,   0,  0, 0, 0},
        {"1440p59.951 lowest delay",                  241500, 2720, 1481, 1443, 1448, cam,  0,   0,  0,   0,  0, 0, 0},
        {"1080p50 flip, PAL camera",                  148500, 2640, 1125, 1084, 1089, pal,  1,   1,  0,   0,  0, 0, 0},
        {"1080p59.94 flip, PAL camera (refused)",     148352, 2200, 1125, 1084, 1089, pal,  1,   1,  0,   0,  0, 0, 0},
        {"1440p59.951 flip, writes ignored",          241500, 2720, 1481, 1443, 1448, cam,  1,   0,  1,   0,  0, 0, 0},
        {"1440p59.951 flip, lengthening ignored",     241500, 2720, 1481, 1443, 1448, cam,  1,   0,  2,   0,  0, 0, 0},
    };
    const scen_t so[] = {
        {"720p59.94 flip",                             74176, 1650, 750,  725,  730, cam,   1,   0,  0,   1,  0, 0, 0},
        {"720p59.94 lowest delay",                     74176, 1650, 750,  725,  730, cam,   0,   0,  0,   1,  0, 0, 0},
        {"1080p60 flip",                              148500, 2200, 1125, 1084, 1089, cam,  1,   0,  0,   1,  0, 0, 0},
        {"1080p120 flip",                             297000, 2200, 1125, 1084, 1089, cam,  1,   0,  0,   1,  0, 0, 0},
        {"1440p59.951 flip",                          241500, 2720, 1481, 1443, 1448, cam,  1,   0,  0,   1,  0, 0, 0},
        {"1440p59.951 flip, period estimate 16.25 ms", 241500, 2720, 1481, 1443, 1448, cam,  1,   0,  0,   1,  16250, 0, 0},
        {"720p59.94 flip, period estimate 16.25 ms",   74176, 1650, 750,  725,  730, cam,   1,   0,  0,   1,  16250, 0, 0},
        {"1440p59.951 flip, period estimate 16.60 ms", 241500, 2720, 1481, 1443, 1448, cam,  1,   0,  0,   1,  16600, 0, 0},
    };
    printf("display lock, app/vlock.c (60 s each; camera field %.1f us NTSC, %.1f PAL):\n", cam, pal);
    for (unsigned i = 0; i < sizeof sc / sizeof sc[0]; i++) run(&sc[i], 60);
    printf("\nthe lock before (app/main.c vl_step as of 2026-11-26):\n");
    quiet_log = 1;
    for (unsigned i = 0; i < sizeof so / sizeof so[0]; i++) run(&so[i], 60);
    printf("\nstarting on the snow, then a picture (40 runs of 45 s each, random phases):\n");
    const scen_t t1 = {"", 241500, 2720, 1481, 1443, 1448, cam, 1, 0, 0, 1, 0, 3, 0}, t2 = {"", 74176, 1650, 750, 725, 730, cam, 1, 0, 0, 1, 0, 3, 0};
    count_runs("before: 1440p59.951 flip", t1, 40);
    count_runs("before: 720p59.94 flip", t2, 40);
    scen_t n1 = t1, n2 = t2; n1.old = n2.old = 0;
    quiet_log = 1;
    count_runs("now: 1440p59.951 flip", n1, 40);
    count_runs("now: 720p59.94 flip", n2, 40);
    // the margin: fixed 1.8 ms against following the lateness, with the box's two kinds of lateness (120 s each)
    printf("\nthe margin (1080p59.94 flip, 120 s; missed: fields complete after their commit deadline, last 60 s):\n");
    const scen_t m1 = {"-margin", 148352, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 0, 0};
    static const char *const jn[3] = {"", "standard path's lateness", "DMA wide's lateness"};
    int bad = 0; double mm[3][2], miss[3][2];
    quiet_log = 1;
    for (jit_model = 1; jit_model <= 2; jit_model++)
        for (adapt_on = 0; adapt_on <= 1; adapt_on++) {
            run(&m1, 120);
            mm[jit_model][adapt_on] = last_margin; miss[jit_model][adapt_on] = n_fld ? 100.0 * (double)n_miss / (double)n_fld : 100;
            printf("  %-26s margin %s %.2f ms (lateness p99.9 %.2f ms), missed %.2f %% of %ld fields\n", jn[jit_model], adapt_on ? "followed" : "fixed   ",
                   last_margin / 1e6, last_q / 1e6, miss[jit_model][adapt_on], n_fld);
        }
    // the picture locking after 3 s of snow (a phase jump in the references): the margin 37 s later, as without it
    const scen_t m2 = {"-margin after the snow", 148352, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 3, 0};
    jit_model = 1; adapt_on = 1;
    double after_snow = 0;
    for (int k = 0; k < 10; k++) { run(&m2, 40); if (last_margin > after_snow) after_snow = last_margin; }
    printf("  standard path's lateness, 3 s of snow first: margin 37 s after the picture at most %.2f ms (10 runs)\n", after_snow / 1e6);
    if (after_snow > 1.85e6) bad = 1;
    adapt_on = 0; jit_model = 0;
    // (expected: the standard path's margin no larger than the fixed one, its misses as few; DMA wide's misses below
    // 0.2 % and a fifth of the fixed margin's or fewer, its margin within 6 ms)
    if (mm[1][1] > 1.85e6 || miss[1][1] > miss[1][0] + 0.1 || miss[2][1] > 0.2 || miss[2][1] > miss[2][0] / 5 || mm[2][1] > 6e6) {
        bad = 1;
    }
    if (bad) printf("  FAIL: the margin does not follow the lateness\n");
    // the screen's view of each style (vlock.c "the style"), DMA wide's lateness: steady, and a channel change every 8 s
    // (the picture gone for 0.3 s, back at a random phase); 90 s each, 3 seeds
    printf("\nthe screen's view (90 s, 3 runs; changes: frames whose length differs from the one before, a minute; step: the\n"
           "largest such; off: the largest distance from the mode's frame; in step: frames within 0.5 ms of the wanted phase;\n"
           "e: the error at the end, + = the vblank earlier than wanted):\n");
    static const char *const stn[3] = {"classic", "gentle", "smooth"};
    const scen_t vs[] = {
        {"-1080p59.94 flip steady",            148352, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 0, 0},
        {"-1080p59.94 flip, channel / 8 s",    148352, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 0, 8},
        {"-1080p60 flip, channel / 8 s",       148500, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 0, 8},
        {"-1080p120 flip, channel / 8 s",      297000, 2200, 1125, 1084, 1089, cam, 1, 0, 0, 0, 0, 0, 8},
        {"-1440p59.951 flip, channel / 8 s",   241500, 2720, 1481, 1443, 1448, cam, 1, 0, 0, 0, 0, 0, 8},
        {"-1080p59.94 lowest delay, ch / 8 s", 148352, 2200, 1125, 1084, 1089, cam, 0, 0, 0, 0, 0, 0, 8},
    };
    jit_model = 2; quiet_log = 1;
    for (unsigned i = 0; i < sizeof vs / sizeof vs[0]; i++)
        for (sim_style = 0; sim_style <= 2; sim_style++) {
            double ch = 0, ins = 0, em = 0; int st = 0, off = 0;
            for (int k = 0; k < 3; k++) {
                run(&vs[i], 90);
                ch += (double)scr_changes / (double)scr_frames * 3600 / 3; ins += 100.0 * (double)scr_ok_frames / (double)(scr_e_n ? scr_e_n : 1) / 3;
                if (scr_maxstep > st) st = scr_maxstep;
                if (scr_maxd > off) off = scr_maxd;
                em += last_e / 1e3 / 3;
            }
            printf("  %-34s %-8s changes %6.1f /min, step %d, off %d lines, in step %5.1f %% of frames, e %+4.0f us\n", vs[i].name + 1, stn[sim_style], ch, st, off, ins, em);
        }
    sim_style = -1; jit_model = 0;
    return bad;
}
