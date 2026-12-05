// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The display lock. Per refresh, just after the vblank:
//  - the camera's field period Fh: a regression of the reference times over the last 2 s, the periods between two
//    references counted against the standard's nominal period (so a wrong estimate can never hold itself: the count
//    is right for any camera within 25 % of the nominal rate), kept only within 1 % of the nominal and only from a
//    window that fits (at most a tenth of the references 1.5 ms off the line: not across the picture's locking);
//  - N = the display's refreshes per field (1; 2 for 119.88 / 120 Hz in flip mode; the lowest-delay mode needs 1);
//  - the phase error: each of the last 15 references gives a wanted vblank instant (flip: the field complete
//    margin_flip + lead before it; lowest delay: the top row scanned out margin after it was written); the wanted
//    instants recur every Fh / N, so each is wrapped against this vblank by Fh / N, and the median is the error e
//    (re-evaluated every refresh against the vblank just passed: the corrections already made are in it, no lag);
//  - lines added to the frame being scanned out: d = (r + 0.1 e + I) / line, r = Fh / N - frame (the rate
//    difference), I an integral (0.002 e a refresh, within half the shortening limit), all in time and turned into
//    lines with the mode's own line time; at most dmax lines longer (AA_VSYNC_MAXLINES, else 0.4 % of the frame, at
//    least 3: 3 at 720p, 4 at 1080p, 5 at 1440p) and dmin shorter (the same, never more than 0.5 %: kestrel-gnd's
//    bound); written only in the first half of a frame;
//  - a large error is pulled in the way that is quicker with the limits (lengthening and shortening move the phase
//    at different speeds when the rate difference is not 0);
//  - refused (logged once, unlocked) when the mode cannot follow the camera: not the camera's rate or a multiple, a
//    multiple in the lowest-delay mode, or a rate difference beyond 70 % of the limits for 2 s;
//  - the margin (2026-12-05): each reference's lateness against the 15 before it (its phase against theirs, the
//    median, by the camera's period), over the last minute; the margin (flip: field complete -> commit deadline;
//    lowest delay: top row written -> scanned out) follows a percentile of it plus 0.25 ms, by at most 20 us a refresh,
//    once 300 references are in: flip the 99.9th, within 1 .. 6 ms (a late field is a whole field dropped, the one
//    before shown twice); lowest delay the 99th, within 0.6 .. 3 ms (a late row only tears, and the mode is chosen for
//    its delay: on the box DMA wide's 99.9th held it at 4 ms, written -> scanned out p50 1.3 -> 4.0 ms for torn
//    refreshes 0.8-2.2 -> 0.2-0.5 %). A jump of the
//    references' phase is not lateness: the window starts afresh when a picture is to be followed again (the snow's
//    phase is not the picture's), the 15 references after that are not counted, nor is one more than a third of a
//    field late (the picture lost and found again at another phase: seen on the box, a margin held at 4.5 ms for a
//    minute by the jump at the start, 1.7 ms after it left the window). The pipeline's
//    lateness is not the same everywhere: on the box (1080p59.94, AA_LATDBG, 2026-12-05) the standard path's fields
//    were p99.9 1.4 ms late, DMA wide's 2.6 .. 3.6 ms (its tracker is busier): with the fixed 1.8 ms margin DMA wide
//    dropped 1.1 % of its fields (each shown a refresh late or not at all, a judder), the standard path 0.06 %.
//    A margin given (AA_VSYNC_MARGIN_US / AA_VSYNC_FLIP_MARGIN_US) is kept as it is;
//  - self-check: pulling in for 5 s without the error shrinking by 30 % is logged once with what was seen (lines at
//    their limit, how much of what the writes asked the vblank really moved, the display's measured frame), then the
//    lock lets go and tries again 30 s later.
//  - the style (2026-12-05 evening, AA_VSYNC_STYLE): what the screen sees. The lines above (style 0, classic) change
//    the frame on ~18 % of refreshes in step on the box (-1 / 0 / +1 mostly, now and then +-2 .. 4 when a late field
//    moves the median or the rate term: the rate from the fit swings by +-1.5 lines), pulling in jumps 0 -> +4 or
//    +4 -> -4 lines in one refresh, and letting go jumps back to the mode's frame at once. An ASUS VG27AQ5A
//    (Adaptive-Sync, up to 210 Hz) flickered over its whole screen with it (2026-11-28; 2026-12-05 after each display
//    mode change, then now and then with channel changes: each one a release, then a pull-in at +-4 lines).
//    Style 1, gentle (the default): in step the frame is the rate's own whole lines (at 1080p59.94 the mode's own)
//    while the error's mean over ~10 refreshes is within -band .. +band / 2 (AA_VSYNC_BAND_US, 300 us); outside it,
//    one line more or less until the error is back at -band / 4: a correction of a few to ~20 refreshes every few
//    seconds (two changes of one line each) instead of changes on ~18 % of refreshes; the vblank ~0.15 ms later than
//    the classic one on average (the error -band / 2 .. 0 most of the time). Pulling in: a proportional share of the
//    error (0.05 a refresh) in whole lines by a sigma-delta, within the rate's own +-2 (AA_VSYNC_PULLLINES; the rate
//    the measured one followed slowly, within 3/4 line of the standard's nominal one); the band takes over once the
//    error has settled. Style 2, smooth: the same pull-in, and in step a proportional-integral loop (the integral the
//    rate) in whole lines by a sigma-delta within the rate's own +-1 (AA_VSYNC_STEPLINES): the error nearest 0, the
//    frame changing on about half the refreshes. Both: at most 1 line of change from one refresh to the next
//    (AA_VSYNC_SLEW), with nothing to follow the rate kept for 3 s (AA_VSYNC_HOLD_MS: a channel change is a pull-in
//    from where it was, not a release and a new start), and letting go a line a refresh back to the mode's frame
//    before the driver's own value goes back (a mode change still lets go at once: the mode is set anew).
#include "vlock.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void say(vlock_t *v, const char *fmt, ...) {
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (v->log) v->log(b);
}
void vlk_setup(vlock_t *v, const aa_frame_length_t *hw, void (*log)(const char *)) {
    memset(v, 0, sizeof *v);
    v->hw = hw; v->log = log; v->kind = -1; v->state = VLK_IDLE;
    v->margin_ns = 1300e3; v->margin_flip_ns = 1800e3; v->lead_ns = 700e3;
    v->adapt = 1; v->adapt_q[0] = 0.99; v->adapt_q[1] = 0.999; v->adapt_guard_ns = 250e3; v->adapt_step_ns = 20e3;
    v->adapt_min_ns[0] = 600e3; v->adapt_max_ns[0] = 3000e3; v->adapt_min_ns[1] = 1000e3; v->adapt_max_ns[1] = 6000e3;
    v->style = 1; v->slew = 1; v->span_step = 1; v->span_pull = 2; v->kp_g = 0.05; v->ki_g = 0.0006; v->hold_ns = 3e9; v->band_ns = 300e3;
}
// the lateness window: one more reference (ns late against those before it; early = 0)
static void late_add(vlock_t *v, double late) {
    int b = late <= 0 ? 0 : (int)(late / 50e3) + 1; if (b >= VLK_LB) b = VLK_LB - 1;
    if (v->lnum >= VLK_LW) v->lhist[v->lring[v->lnum % VLK_LW]]--;
    v->lring[v->lnum % VLK_LW] = (uint16_t)b; v->lhist[b]++; v->lnum++;
}
static void late_reset(vlock_t *v) { memset(v->lhist, 0, sizeof v->lhist); v->lnum = 0; v->late_q = 0; v->late_skip = VLK_NE; }
// the margin toward the lateness quantile plus the guard (vlock.c top: the margin)
static void margin_adapt(vlock_t *v) {
    const unsigned n = v->lnum < VLK_LW ? v->lnum : VLK_LW;
    if (!v->adapt || n < 300 || v->kind < 0) return;
    const int k = v->kind ? 1 : 0;
    const unsigned want = (unsigned)ceil(v->adapt_q[k] * n); unsigned c = 0; int b = 0;
    for (; b < VLK_LB - 1; b++) { c += v->lhist[b]; if (c >= want) break; }
    v->late_q = b * 50e3;
    double tgt = v->late_q + v->adapt_guard_ns;
    if (tgt < v->adapt_min_ns[k]) tgt = v->adapt_min_ns[k];
    if (tgt > v->adapt_max_ns[k]) tgt = v->adapt_max_ns[k];
    double *m = k ? &v->margin_flip_ns : &v->margin_ns;
    if (tgt > *m + v->adapt_step_ns) *m += v->adapt_step_ns; else if (tgt < *m - v->adapt_step_ns) *m -= v->adapt_step_ns; else *m = tgt;
}
static void window_reset(vlock_t *v, int64_t t) { v->pi_since = t; v->eh_t = t; v->neh = 0; v->s_meas = v->s_cmd = 0; v->nfr = v->nlim = 0; }
void vlk_release(vlock_t *v, int at_once) {
    if (v->taken && v->hw) {
        if (at_once || !v->style) {
            if (v->d && v->have_mode) { v->hw->set_total(v->m.vtotal); v->d = 0; }
            if (at_once) { v->hw->restore(); v->taken = 0; v->restore_pending = 0; }
            else v->restore_pending = 1;
            v->releasing = 0;
        } else v->releasing = 1;            // (gentle / rare: vlk_step takes the lines home a line a refresh, then the driver's value)
    }
    if (!v->releasing) v->d = 0;
    if (v->state == VLK_PULLING || v->state == VLK_IN_STEP) v->state = VLK_IDLE;
    v->I = 0; v->dir = 0; v->said_in = 0; v->fix = 0; v->acc = 0;
}
// gentle / rare: d lines in the frame being scanned out, at most slew lines from the frame before (d_frame)
static void put_lines(vlock_t *v, const vlk_in_t *in, long d, int d_frame) {
    if (v->slew > 0) { if (d > d_frame + v->slew) d = d_frame + v->slew; if (d < d_frame - v->slew) d = d_frame - v->slew; }
    if (d > v->dmax) d = v->dmax;
    if (d < -v->dmin) d = -v->dmin;
    if (d != v->d && (double)(in->now - in->v0) < v->Pm / 2) { v->hw->set_total(v->m.vtotal + (int)d); v->d = (int)d; v->writes++; }
}
static void acc_take(vlock_t *v) { v->acc -= v->d; if (v->acc > 1) v->acc = 1; if (v->acc < -1) v->acc = -1; }
void vlk_set_mode(vlock_t *v, const vlk_mode_t *m) {
    vlk_release(v, 1);
    v->m = *m; v->have_mode = m->clock_khz > 0 && m->htotal > 0 && m->vtotal > 0;
    if (!v->have_mode) return;
    v->Lt = m->htotal * 1e6 / m->clock_khz; v->Pm = m->vtotal * v->Lt;
    int dm = v->maxl_env > 0 ? v->maxl_env : (int)(0.004 * m->vtotal);
    if (dm < 3) dm = 3;
    if (dm > 20) dm = 20;
    v->dmax = dm; v->dmin = (int)(0.005 * m->vtotal) < dm ? (int)(0.005 * m->vtotal) : dm;
    if (v->dmin < 1) v->dmin = 1;
    v->state = VLK_IDLE; v->said_refused = 0; v->note[0] = 0; v->v0_prev = 0; v->p0 = 0; v->backoff_until = 0;
    window_reset(v, 0);
}
int vlk_active(const vlock_t *v) { return v->state == VLK_PULLING || v->state == VLK_IN_STEP; }
const char *vlk_state_name(const vlock_t *v) {
    switch (v->state) { case VLK_PULLING: return "pulling in"; case VLK_IN_STEP: return "in step"; case VLK_REFUSED: return "off (mode)"; case VLK_GAVE_UP: return "gave up"; default: return "idle"; }
}
static void refuse(vlock_t *v, const char *note, const char *fmt, ...) {
    if (v->taken || vlk_active(v)) vlk_release(v, 0);
    v->state = VLK_REFUSED;
    snprintf(v->note, sizeof v->note, "%s", note);
    va_list ap; va_start(ap, fmt); vsnprintf(v->why, sizeof v->why, fmt, ap); va_end(ap);
    if (!v->said_refused) { v->said_refused = 1; if (v->log) v->log(v->why); }
}
// the camera's field period (see the top of the file)
static void est_period(vlock_t *v, double Fnom) {
    const unsigned n = v->nref < VLK_HIST ? v->nref : VLK_HIST;
    if (n < 30) return;
    const int64_t t0 = v->ref[(v->nref - 1) % VLK_HIST]; int64_t prev = t0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0; long x = 0; int cnt = 0;
    for (unsigned k = 0; k < n; k++) {
        const int64_t t = v->ref[(v->nref - 1 - k) % VLK_HIST];
        if (k) {
            const double dt = (double)(prev - t); const long c = lround(dt / Fnom);
            if (c < 1 || fabs(dt - (double)c * Fnom) > 0.25 * Fnom) break;
            x += c;
        }
        if (t0 - t > 2200000000LL) break;
        prev = t;
        const double y = (double)(t0 - t);
        sx += (double)x; sy += y; sxx += (double)x * (double)x; sxy += (double)x * y; cnt++;
    }
    if (cnt < 30 || x < 30) return;
    const double den = cnt * sxx - sx * sx; if (den <= 0) return;
    const double F = (cnt * sxy - sx * sy) / den, b = (sy - F * sx) / cnt;
    // a window with a phase jump in it (the picture locking after the snow: seen on the box, the estimate 0.3 % off
    // and the lock refusing for a second or two) fits badly: not taken. The references' own jitter is ~0.3 ms (sd),
    // and a few come late by milliseconds (blocks delayed): more than a tenth of them 1.5 ms off the line is a jump.
    prev = t0; x = 0; int far = 0;
    for (int k = 0; k < cnt; k++) {
        const int64_t t = v->ref[(v->nref - 1 - (unsigned)k) % VLK_HIST];
        if (k) x += lround((double)(prev - t) / Fnom);
        prev = t;
        if (fabs((double)(t0 - t) - (b + F * (double)x)) > 1.5e6) far++;
    }
    v->fit_far = far;
    if (far * 10 <= cnt && fabs(F / Fnom - 1) < 0.01) { v->Fh = F; v->fit_n = cnt; }
}
static int cmp_d(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
void vlk_step(vlock_t *v, const vlk_in_t *in) {
    if (!v->have_mode || !v->hw) return;
    const double Lt = v->Lt, Pm = v->Pm;
    if (v->restore_pending) { v->restore_pending = 0; v->hw->restore(); v->taken = 0; }
    const int d_frame = v->taken ? v->d : 0;          // the lines in the frame before (this one's until written below)
    if (d_frame != v->dlast) v->changes++;
    v->dlast = d_frame;
    if (v->releasing) {                                 // (gentle / rare: home a line a refresh, then the driver's value)
        if (!v->taken) v->releasing = 0;
        else if (v->d) put_lines(v, in, 0, d_frame);
        else { v->hw->restore(); v->taken = 0; v->releasing = 0; }
    }
    // the display's response: the vblank interval against the frame length in effect over it
    if (v->v0_prev && in->seq != v->seq_prev) {
        const uint32_t frn = in->seq - v->seq_prev;
        if (frn >= 1 && frn <= 3) {
            const double fr = frn, meas = (double)(in->v0 - v->v0_prev), base = meas / fr - v->d_eff * Lt;
            v->p0 = v->p0 > 0 ? v->p0 + 0.02 * (base - v->p0) : base;
            v->s_meas += meas - fr * Pm; v->s_cmd += fr * v->d_eff * Lt; v->nfr += (long)frn;
            if (v->d_eff && (v->d_eff >= v->dmax || v->d_eff <= -v->dmin)) v->nlim += (long)frn;
        }
    }
    v->v0_prev = in->v0; v->seq_prev = in->seq;
    // references -> history (the period) and wanted vblank instants (the phase)
    const double Fnom = in->pal ? 20.0e6 : 1001.0e9 / 60000.0;
    if (in->nrefs && in->kind != v->kind) { v->kind = in->kind; v->nref = 0; v->nvw = 0; v->vw_w = 0; late_reset(v); }
    const double A = (v->m.vtotal - v->m.vsync_start + v->m.dst_y) * Lt;   // vblank event -> the picture's top line
    for (int i = 0; i < in->nrefs; i++) {
        const int64_t t = in->refs[i];
        v->ref[v->nref % VLK_HIST] = t; v->nref++;
        v->vw[v->vw_w] = v->kind == 0 ? (double)t + v->margin_ns - A : (double)t + v->margin_flip_ns + v->lead_ns;
        v->vw_w = (v->vw_w + 1) % VLK_NE; if (v->nvw < VLK_NE) v->nvw++;
    }
    if (v->Fh <= 0 || fabs(v->Fh / Fnom - 1) >= 0.01) { v->Fh = Fnom; v->fit_n = 0; }
    if (in->nrefs) est_period(v, Fnom);
    // each new reference's lateness: its phase against the median of the 15 before it, by the camera's period
    if (in->want && !v->want_prev) late_reset(v);
    v->want_prev = in->want;
    for (int i = 0; in->want && i < in->nrefs; i++) {
        const unsigned k = v->nref - (unsigned)in->nrefs + (unsigned)i;
        if (k < VLK_NE) continue;
        if (v->late_skip > 0) { v->late_skip--; continue; }
        const int64_t t = v->ref[k % VLK_HIST];
        double ph[VLK_NE];
        for (int j = 0; j < VLK_NE; j++) { double d = fmod((double)(v->ref[(k - 1 - (unsigned)j) % VLK_HIST] - t), v->Fh); if (d >= v->Fh / 2) d -= v->Fh; if (d < -v->Fh / 2) d += v->Fh; ph[j] = d; }
        qsort(ph, VLK_NE, sizeof ph[0], cmp_d);
        if (-ph[VLK_NE / 2] < v->Fh / 3) late_add(v, -ph[VLK_NE / 2]);
    }
    margin_adapt(v);
    // something to follow?
    if (!in->want || in->v0 < v->backoff_until) {
        if (!v->idle_since) v->idle_since = in->v0;
        if (vlk_active(v) && in->v0 - v->idle_since > (v->style ? v->hold_ns : 500e6)) { vlk_release(v, 0); say(v, "app: display lock: released (nothing to follow)"); }
        else if (vlk_active(v) && v->style && v->taken && !v->releasing) {
            // gentle / rare: the rate kept meanwhile (the phase stays where it was: the same camera back needs no pull-in)
            const double c = v->I / Lt; const long rc = lround(c);
            long d = rc;
            if (v->style == 2) { v->acc += c; d = lround(v->acc); }
            if (d > rc + v->span_step) d = rc + v->span_step;
            if (d < rc - v->span_step) d = rc - v->span_step;
            put_lines(v, in, d, d_frame);
            if (v->style == 2) acc_take(v);
        }
        v->d_eff = v->taken ? v->d : 0;
        return;
    }
    v->idle_since = 0;
    // can this mode follow the camera at all?
    const int N = (int)lround(v->Fh / Pm);
    if (N < 1 || N > 4 || fabs(v->Fh / N - Pm) > 0.01 * Pm) {
        refuse(v, "Refresh Sync off: the rate does not suit the camera", "app: display lock: off: the screen's %.3f Hz is neither the camera's %.3f Hz nor a multiple of it",
               1e9 / Pm, 1e9 / v->Fh);
        v->d_eff = v->taken ? v->d : 0; return;
    }
    if (N > 1 && v->kind == 0) {
        refuse(v, "Refresh Sync off: lowest delay needs the camera's rate", "app: display lock: off: the lowest-delay display needs the screen at the camera's rate (%.3f Hz), not %d times it",
               1e9 / v->Fh, N);
        v->d_eff = v->taken ? v->d : 0; return;
    }
    const double Fs = v->Fh / N, r = Fs - Pm;
    if (r > 0.7 * v->dmax * Lt || -r > 0.7 * v->dmin * Lt) {
        // (only when it lasts 2 s: an estimate still settling after the picture locked looked like this on the box)
        if (!v->far_since) v->far_since = in->v0;
        if (in->v0 - v->far_since < 2000000000LL) { v->d_eff = v->taken ? v->d : 0; return; }
        refuse(v, "Refresh Sync off: the rate is too far from the camera's", "app: display lock: off: the screen's frame differs from the camera's field%s by %+.2f lines; the lock moves it by at most +%d / -%d",
               N > 1 ? " share" : "", r / Lt, v->dmax, v->dmin);
        v->d_eff = v->taken ? v->d : 0; return;
    }
    v->far_since = 0;
    if (v->state == VLK_REFUSED) { v->state = VLK_IDLE; v->said_refused = 0; v->note[0] = 0; }
    v->N = N; v->r_ns = r;
    v->releasing = 0;                                   // (wanted again while going home: on from the lines there are)
    if (!v->taken) {
        if (v->hw->take_mode(v->m.vtotal, v->m.vsync_end - v->m.vsync_start)) {     // (the hook says why)
            refuse(v, "Refresh Sync off: not available", "app: display lock: off: the frame length register does not hold this mode (next try in 30 s)");
            v->backoff_until = in->v0 + 30000000000LL; v->d_eff = 0;
            return;
        }
        v->taken = 1; v->d = 0;
    }
    // gentle / smooth: the integral is the rate, within 3/4 line of the standard's nominal one (cameras are within
    // ~100 ppm of it, 0.1 line; the fit's swings, +-1.5 lines on the box, are not the rate), from the measured one
    const double r0 = Fnom / N - Pm, Ilo = fmax(r0 - 0.75 * Lt, -v->dmin * Lt), Ihi = fmin(r0 + 0.75 * Lt, v->dmax * Lt);
    if (v->state == VLK_IDLE || v->state == VLK_GAVE_UP) {
        v->state = VLK_PULLING; window_reset(v, in->v0);
        if (v->style) { v->I = fmin(fmax(r, Ilo), Ihi); v->acc = 0; v->fix = 0; }
    }
    if (v->nvw < 8) { v->d_eff = v->d; return; }
    // the phase error
    double es[VLK_NE];
    for (int i = 0; i < v->nvw; i++) { double e = fmod(v->vw[i] - (double)in->v0, Fs); if (e >= Fs / 2) e -= Fs; if (e < -Fs / 2) e += Fs; es[i] = e; }
    qsort(es, (size_t)v->nvw, sizeof es[0], cmp_d);
    const double e = es[v->nvw / 2]; v->e_med = e;
    // the way to pull in: lengthening moves the phase by dmax lines - r a frame, shortening by dmin lines + r (gentle /
    // smooth: the rate's own lines +- the pulling-in span, the rate the integral)
    double l_hi = v->dmax, l_lo = -v->dmin, rr = r;
    if (v->style) {
        const long rc = lround(v->I / Lt); rr = v->I;
        if (rc + v->span_pull < l_hi) l_hi = (double)(rc + v->span_pull);
        if (rc - v->span_pull > l_lo) l_lo = (double)(rc - v->span_pull);
    }
    const double sl_len = l_hi * Lt - rr, sl_sh = -l_lo * Lt + rr;
    if (v->dir && ((v->dir > 0 && e > 0) || (v->dir < 0 && e < 0)) && fabs(e) < Fs / 4) v->dir = 0;
    if (!v->dir && v->state != VLK_IN_STEP && fabs(e) > 1e6) {
        if (e > 0) v->dir = (Fs - e) / sl_sh < 0.8 * e / sl_len ? -1 : 0;
        else v->dir = (Fs + e) / sl_len < 0.8 * -e / sl_sh ? 1 : 0;
    }
    double eu = e;
    if (v->dir > 0 && e < 0) eu = e + Fs;
    if (v->dir < 0 && e > 0) eu = e - Fs;
    // the lines
    if (!v->style) {
        const double kp = 0.1, ki = 0.002, Imax = 0.5 * v->dmin * Lt;
        const double u = (r + kp * eu + v->I) / Lt;
        long d = lround(u); if (d > v->dmax) d = v->dmax; if (d < -v->dmin) d = -v->dmin;
        const int sat = (u > v->dmax + 0.5 && eu > 0) || (u < -v->dmin - 0.5 && eu < 0);
        if (fabs(eu) < 2e6 && !sat) { v->I += ki * eu; if (v->I > Imax) v->I = Imax; if (v->I < -Imax) v->I = -Imax; }
        if (d != v->d && (double)(in->now - in->v0) < Pm / 2) { v->hw->set_total(v->m.vtotal + (int)d); v->d = (int)d; v->writes++; }
    } else {
        // gentle / smooth (the top of the file: the style): the rate's own lines (the integral) +- the span, whole lines
        const double c = v->I / Lt; const long rc = lround(c);
        const int span = v->state == VLK_IN_STEP ? v->span_step : v->span_pull;
        long hi = rc + span, lo = rc - span; if (hi > v->dmax) hi = v->dmax; if (lo < -v->dmin) lo = -v->dmin;
        // (the error's mean over ~10 refreshes: the references' jitter, ~0.1 ms in the median on the box, does not start a
        // correction; the error drifts by ~0.5 us a refresh in step)
        v->es = v->state == VLK_IN_STEP ? v->es + 0.1 * (eu - v->es) : eu;
        if (v->state != VLK_IN_STEP) v->banded = 0;
        else if (v->style == 1 && !v->banded && fabs(v->es) < 0.3 * v->band_ns) { v->banded = 1; v->free_n = 1000; }   // (the loop settled first)
        const int band = v->banded;
        long d;
        if (band) {
            // gentle in step: the rate's whole lines while the error is within -band .. +band / 2; outside, one line
            // more or less until the error is back at -band / 4. The rate (the integral) as the loop had it when it
            // settled; a correction needed again the same way within half a second of the one before means its whole lines are not the
            // nearest (off by half a line or more): a quarter of a line that way (box: the references wander by
            // 0.3-0.5 ms on DMA wide, quick corrections both ways are that, not the rate). (Not an integral of the error: its
            // saw-tooth within the band is not centred on the target, and the rate walked to half a line in the model.)
            const double tgt = -0.25 * v->band_ns, x = eu - tgt;
            if (!v->fix && (v->es > 0.5 * v->band_ns || v->es < -v->band_ns)) {
                const int was = v->fix_last; v->fix = v->es > tgt ? 1 : -1; v->fix_last = v->fix;
                if (v->free_n < 30 && was == v->fix) v->I = fmin(fmax(v->I + 0.25 * Lt * v->fix, Ilo), Ihi);
                v->free_n = 0;
            } else if (v->fix && x * v->fix <= 0) { v->fix = 0; v->free_n = 0; v->es = eu; }   // (the mean starts again: its lag would start the next one)
            v->free_n++;
            if (v->fix && v->free_n % 60 == 0) v->I = fmin(fmax(v->I + 0.25 * Lt * v->fix, Ilo), Ihi);   // (a correction that does not come back)
            d = lround(v->I / Lt) + v->fix; v->acc = 0;
        } else {
            const double u = c + v->kp_g * eu / Lt;
            // (smooth: the integral only near the phase: further out the span and the slew hold the lines, and it wound
            // up to its limit in the model; there it follows the measured rate slowly instead: a pull-in started on the
            // snow's rate is not held to it. Gentle: no integral of the error, it overshot the pull-in's end by half a
            // line of rate in the model: the measured rate, slowly, until the band takes over)
            if (v->style == 2 && fabs(eu) < 0.5e6) v->I += v->ki_g * eu;
            else v->I += 0.02 * (r - v->I);
            v->I = fmin(fmax(v->I, Ilo), Ihi);
            v->acc += u; d = lround(v->acc);
            v->fix = 0;
        }
        if (d > hi) d = hi;
        if (d < lo) d = lo;
        put_lines(v, in, d, d_frame);
        if (!band) acc_take(v);
    }
    v->d_eff = v->d;
    // in step
    if (v->state == VLK_PULLING && fabs(e) < 500000) {
        v->state = VLK_IN_STEP; v->note[0] = 0;
        if (!v->said_in) { v->said_in = 1; say(v, "app: display lock: in step (camera field %.3f us, display frame %.3f us%s)", v->Fh / 1e3, Pm / 1e3, N > 1 ? ", every second refresh" : ""); }
    } else if (v->state == VLK_IN_STEP && fabs(e) > 1000000) { v->state = VLK_PULLING; window_reset(v, in->v0); }
    // the self-check
    if (v->state == VLK_PULLING) {
        if (in->v0 - v->eh_t >= 1000000000) { memmove(v->eh + 1, v->eh, 7 * sizeof v->eh[0]); v->eh[0] = fabs(eu); v->eh_t = in->v0; if (v->neh < 8) v->neh++; }
        if (in->v0 - v->pi_since > 5000000000LL && v->neh >= 6 && fabs(eu) > 0.7 * v->eh[5]) {
            const double eff = fabs(v->s_cmd) > 10 * Lt ? v->s_meas / v->s_cmd : NAN; const int limp = v->nfr ? (int)(100 * v->nlim / v->nfr) : 0;
            const char *cause = !isnan(eff) && eff < 0.3 ? "the frame length writes did not move the vblank" : limp > 80 ? "the lines were at their limit all along" :
                                fabs(v->p0 - Pm) > 0.25 * Lt ? "the display's frame is not the mode's" : "the error does not shrink";
            snprintf(v->why, sizeof v->why, "app: display lock: no pull-in in %.0f s (error %+.2f ms, %+.2f 5 s before): %s", (in->v0 - v->pi_since) / 1e9, eu / 1e6,
                     (eu < 0 ? -1 : 1) * v->eh[5] / 1e6, cause);
            say(v, "%s; lines at the limit (+%d / -%d) in %d %% of frames; the vblank moved %s%.0f %% of what the writes asked (%+.0f us asked, %+.0f us seen over %ld frames); "
                   "display frame at the mode's length %.1f us measured, %.1f us by the mode; camera field %.1f us (nominal %.1f), %d refresh%s a field; rate term %+.2f lines, integral %+.2f lines; "
                   "released, next try in 30 s", v->why, v->dmax, v->dmin, limp, isnan(eff) ? "(too little asked to tell) " : "", isnan(eff) ? 0.0 : 100 * eff, v->s_cmd / 1e3, v->s_meas / 1e3, v->nfr,
                v->p0 / 1e3, Pm / 1e3, v->Fh / 1e3, Fnom / 1e3, N, N > 1 ? "es" : "", r / Lt, v->I / Lt);
            vlk_release(v, 0);
            v->state = VLK_GAVE_UP; v->backoff_until = in->v0 + 30000000000LL;
            snprintf(v->note, sizeof v->note, "Refresh Sync could not follow (log)");
            v->d_eff = v->taken ? v->d : 0;
        }
    }
}
