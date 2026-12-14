// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Reception log: one CSV line per field (about 60 a second, ~120 bytes: about 0.45 MB a minute) with what the
// reception looked like: lock, C/N, line sync, both antennas' levels and fades, losses, the options in use. The reader
// thread adds every stream frame's antenna probe into running totals (one writer, plain 64-bit counters); the tracking
// thread, at the end of each field, copies the totals and the demodulator's statistics into a ring (no lock, no
// allocation, no I/O: about a microsecond); a thread in the idle scheduling class takes the records off the ring, makes
// the differences and writes the lines. A full ring drops records (noted in the file); the picture never waits for it.
// tools/rxlog_stats.py reads the files.
#define _GNU_SOURCE
#include <pthread.h>
#include <math.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "aa_rxlog.h"

typedef struct {
    double t; aa_rxlog_snap_t s;
    uint64_t sw, pn, sa, sb, fa, fb, f2, late, late_n;
} rec_t;
#define RN 1024                                        // 17 s of fields
static rec_t ring[RN];
static volatile uint64_t head, tail, lostrec;
static volatile int on, optv; static FILE *lf; static pthread_t th; static double t0; static int fastc;
// (a running total's difference over a field; a total that went back - the decoder started again, or the other decoder
// took over - gives 0 for that field, not 2^64 less the step)
static uint64_t dlt(uint64_t a, uint64_t b) { return a >= b ? a - b : 0; }
static aa_rxlog_opts_fn opts_fn;
// per-frame totals (reader thread only)
static volatile uint64_t rl_sw, rl_pn, rl_sa, rl_sb, rl_fa, rl_fb, rl_f2, rl_late, rl_late_n;

static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec + ts.tv_nsec * 1e-9; }

void rxl_frame(const uint8_t *p) {
    static int prev_ch = -1, prev_valid; static float ref;
    const uint32_t sa = (uint32_t)p[36] | (uint32_t)p[37] << 8, sb = (uint32_t)p[38] | (uint32_t)p[39] << 8;
    const int ch = p[26] & 1, perline = (p[26] >> 1) & 1;
    if (perline) rl_sw += p[41];                                  // (byte 40 holds the chains, byte 41 counts the switches)
    else if (prev_ch >= 0 && ch != prev_ch) rl_sw++;
    if (sa || sb) {
        rl_pn++; rl_sa += sa; rl_sb += sb;
        const uint32_t mx = sa > sb ? sa : sb;
        if (ref <= 0) ref = (float)mx;
        else if ((float)mx > 0.3f * ref) ref += 0.002f * ((float)mx - ref);    // (the level both are held against: ~0.2 s)
        const float t10 = 0.316f * ref;                                           // 10 dB below it
        rl_fa += sa < t10; rl_fb += sb < t10; rl_f2 += mx < t10;
        // the frame before's chain against what this frame's probe (taken during that frame) says: over 3 dB worse?
        if (prev_valid && !perline && prev_ch >= 0) {
            const uint64_t got = prev_ch ? sb : sa, other = prev_ch ? sa : sb;
            rl_late_n++; rl_late += 2 * got * got < other * other;                 // (power ratio 2 = 3 dB)
        }
        prev_valid = 1;
    }
    prev_ch = ch;
}

// (STREAM mode 53: the radio switches per unit; switches = its count, probe_a / probe_b = the square roots of its chain
// levels (mean I^2 + Q^2 of its probes, header 74 / 72), fade_* against them as above; late: none (-1))
void rxl_dma53(unsigned sw, unsigned lev_a, unsigned lev_b) {
    static float ref;
    rl_sw += sw;
    const uint32_t sa = (uint32_t)lrintf(sqrtf((float)lev_a)), sb = (uint32_t)lrintf(sqrtf((float)lev_b));
    if (!sa && !sb) return;
    rl_pn++; rl_sa += sa; rl_sb += sb;
    const uint32_t mx = sa > sb ? sa : sb;
    if (ref <= 0) ref = (float)mx;
    else if ((float)mx > 0.3f * ref) ref += 0.002f * ((float)mx - ref);
    const float t10 = 0.316f * ref;
    rl_fa += sa < t10; rl_fb += sb < t10; rl_f2 += mx < t10;
}

void rxl_field(const aa_rxlog_snap_t *s) {
    if (!on) return;
    const uint64_t h = head;
    if (h - __atomic_load_n(&tail, __ATOMIC_ACQUIRE) >= RN) { lostrec++; return; }
    rec_t *r = &ring[h % RN];
    r->t = now_s(); r->s = *s;
    r->sw = rl_sw; r->pn = rl_pn; r->sa = rl_sa; r->sb = rl_sb; r->fa = rl_fa; r->fb = rl_fb; r->f2 = rl_f2; r->late = rl_late; r->late_n = rl_late_n;
    __atomic_store_n(&head, h + 1, __ATOMIC_RELEASE);
}

static void *writer(void *arg) {
    (void)arg;
    { struct sched_param sp; memset(&sp, 0, sizeof sp); pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp); }
    FILE *f = lf; rec_t pv; int have = 0; double t_sync = now_s(); int ov = -1; uint64_t lr = 0;
    memset(&pv, 0, sizeof pv);
    for (;;) {
        const int run = on;
        if (ov != optv) { ov = optv; char b[600]; b[0] = 0; if (opts_fn) opts_fn(b, sizeof b); fprintf(f, "# options: %s\n", b); }
        uint64_t t = tail;
        const uint64_t h = __atomic_load_n(&head, __ATOMIC_ACQUIRE);
        for (; t < h; t++) {
            const rec_t r = ring[t % RN];
            __atomic_store_n(&tail, t + 1, __ATOMIC_RELEASE);
            if (!have) { pv = r; have = 1; continue; }
            const aa_rxlog_snap_t *a = &r.s, *b = &pv.s;
            const double dl = (double)dlt(a->hs_lines, b->hs_lines), dpn = (double)dlt(r.pn, pv.pn), dlines = (double)dlt(a->lines, b->lines);
            double hs = dl > 0 ? 100.0 * (double)dlt(a->hs_sync, b->hs_sync) / dl : 0.0; if (hs > 100.0) hs = 100.0;
            fprintf(f, "%.3f,%llu,%d,%c,%.1f,%.0f,%d,%.1f,%llu,%llu,%llu,%llu,%llu,%.1f,%llu,%.0f,%.0f,%.1f,%.1f,%.1f,%.1f,%d,%llu,%llu,%llu,%.2f,%d",
                    r.t - t0, (unsigned long long)a->field, a->locked, a->pal ? 'P' : 'N', a->cn_db, a->amp, a->gain,
                    hs, (unsigned long long)dlt(a->coasted, b->coasted), (unsigned long long)a->hlost,
                    (unsigned long long)dlt(a->frames, b->frames), (unsigned long long)dlt(a->lost, b->lost), (unsigned long long)dlt(a->dropped, b->dropped),
                    dlines > 0 ? 100.0 * (double)dlt(a->linesb, b->linesb) / dlines : 0.0, (unsigned long long)dlt(r.sw, pv.sw),
                    dpn > 0 ? (double)dlt(r.sa, pv.sa) / dpn : 0.0, dpn > 0 ? (double)dlt(r.sb, pv.sb) / dpn : 0.0,
                    dpn > 0 ? 100.0 * (double)dlt(r.fa, pv.fa) / dpn : 0.0, dpn > 0 ? 100.0 * (double)dlt(r.fb, pv.fb) / dpn : 0.0,
                    dpn > 0 ? 100.0 * (double)dlt(r.f2, pv.f2) / dpn : 0.0,
                    r.late_n > pv.late_n ? 100.0 * (double)dlt(r.late, pv.late) / (double)(r.late_n - pv.late_n) : -1.0,
                    a->weak, (unsigned long long)dlt(a->held, b->held), (unsigned long long)dlt(a->disp_drop, b->disp_drop), (unsigned long long)dlt(a->disp_rep, b->disp_rep), a->sync_mhz, a->afc_khz);
            if (fastc) fprintf(f, ",%llu,%d,%d", (unsigned long long)dlt(a->held_rows, b->held_rows), a->miss_run, a->miss_run >= 0 ? a->miss_run_line : -1);
            fputc('\n', f);
            pv = r;
        }
        if (lostrec != lr) { lr = lostrec; fprintf(f, "# records dropped (the writer was behind): %llu so far\n", (unsigned long long)lr); }
        if (now_s() - t_sync >= 2.0 || !run) { fflush(f); fdatasync(fileno(f)); t_sync = now_s(); }   // (a power cut loses ~2 s)
        if (!run) break;
        usleep(100000);
    }
    return NULL;
}

int rxl_start(const char *path, const char *note, const char *version, aa_rxlog_opts_fn fn) { return rxl_start2(path, note, version, fn, 0); }
int rxl_start2(const char *path, const char *note, const char *version, aa_rxlog_opts_fn fn, int fast_cols) {
    if (on || !path) return -1;
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    const time_t now = time(NULL); struct tm tm_; localtime_r(&now, &tm_); char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm_);
    fprintf(f, "# AnalogAscention reception log 1, version %s, started %s%s%s\n", version ? version : "?", ts, note && *note ? ", " : "", note ? note : "");
    fprintf(f, "# one line per field. probe_a/b: |I|+|Q| sums of the radio's antenna probe (4 reads); fade_*: %% of the probes 10 dB\n"
               "# below the running level; late: %% of frames whose antenna was over 3 dB worse than the other one frame later (-1: per-line\n"
               "# switching, or no probes); held_frames: stream frames (0.38 ms each) held by the fade hold%s; t_s: seconds from the start;\n"
               "# sync_tip_mhz: the tracked sync tip from the LO (the receiver's notch is at 0); afc_khz: the LO's AFC offset\n", fast_cols ? " (the classic decoder's)" : "");
    if (fast_cols)
        fprintf(f, "# coasted: locked lines without a sync pulse found, the fade hold's included; held_rows: picture rows the fast decoder's fade\n"
                   "# hold kept from the field before; sync_miss_run: the field's longest run of lines in a row without a sync pulse found (the fade\n"
                   "# hold's lines neither count nor break it; a run going on at the field's end counts in both), sync_miss_line: the field\n"
                   "# line it began on, as the decoder counts them (0 .. 262 NTSC, 0 .. 312 PAL; the broad pulses of the vertical sync are on 3 .. 5\n"
                   "# with NTSC, 2 .. 4 with PAL, the picture from about 20; -1: no run, no vertical lock then, or the classic decoder)\n");
    fprintf(f, "t_s,field,locked,std,cn_db,amp,gain,hsync_pct,coasted,hlost_total,frames,frames_lost,blocks_dropped,chain_b_pct,switches,"
               "probe_a,probe_b,fade_a_pct,fade_b_pct,fade_both_pct,late_pct,weak_assist,held_frames,display_dropped,display_repeated,sync_tip_mhz,afc_khz%s\n",
               fast_cols ? ",held_rows,sync_miss_run,sync_miss_line" : "");
    lf = f; opts_fn = fn; t0 = now_s(); tail = head; optv++; fastc = fast_cols != 0;
    __atomic_store_n(&on, 1, __ATOMIC_RELEASE);
    if (pthread_create(&th, NULL, writer, NULL)) { on = 0; fclose(f); lf = NULL; return -1; }
    return 0;
}
void rxl_stop(void) {
    if (!on) return;
    __atomic_store_n(&on, 0, __ATOMIC_RELEASE);
    pthread_join(th, NULL);
    fclose(lf); lf = NULL;
}
int  rxl_active(void) { return on; }
void rxl_options_changed(void) { optv++; }
