// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The LO AFC against the receiver's notch at its LO (make apptest). aa_engine.c is compiled in here with a stand-in for
// the radio library (as narrow_test.c). A model of the loop, 50 ms ticks as the gain thread's: the tracked sync tip
// is the transmitter's own place plus the AFC offset (plus a picture-dependent wander), and the picture flag breaks
// while the tip is within 0.3 MHz of the LO (on 1 tick in 4: what the tester's capture of 2026-12-07 showed, 10-20
// lock losses a second). Checked, with the endless step's timing (mode 59):
//  - the tester's VTX (tip 0.9 MHz below the LO at AFC 0): the tip never sits on the notch for more than 0.3 s and
//    ends at the target (the rule before walked it in 300 kHz steps onto the notch and kept it there: printed);
//  - a tip that starts on the notch is out within 1 s, picture flag or not;
//  - a transmitter that needs +2.4 MHz gets there (the range was +-1.5 MHz);
//  - the owner's VTX (tip at the target): no move; with a picture wander of +-0.25 MHz never on the notch; the tester's
//    with +-0.4 MHz: never more than 0.3 s at a time;
//  - no levels found (noise): no move.
//   afc_test           exit status 0 when every check passes
#define _GNU_SOURCE
#include "aa_engine.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- the radio: the library's calls (no reply needed)
static struct { int x; } the_host_, the_dev_, the_handle_;
int bb_host_connect(bb_host_t **h, const char *addr, int port) { (void)addr; (void)port; *h = (bb_host_t *)&the_host_; return 0; }
int bb_host_disconnect(bb_host_t *h) { (void)h; return 0; }
int bb_dev_getlist(bb_host_t *h, bb_dev_list_t **pl) { (void)h; bb_dev_list_t *l = calloc(2, sizeof *l); if (!l) return -1; l[0] = (bb_dev_t *)&the_dev_; *pl = l; return 1; }
int bb_dev_freelist(bb_dev_list_t *pl) { free(pl); return 0; }
bb_dev_handle_t *bb_dev_open(bb_dev_t *d) { (void)d; return (bb_dev_handle_t *)&the_handle_; }
int bb_ioctl_ex(bb_dev_handle_t *d, uint32_t req, const void *in, void *out, int to) { (void)d; (void)req; (void)in; (void)out; (void)to; return 0; }
void arlink_set_heartbeat(int ms) { (void)ms; }
int arlink_devfd(void) { return 1000; }
int arlink_request(uint32_t req, const void *in, uint32_t n, void *out, uint32_t cap, uint32_t *got, int to) {
    (void)req; (void)in; (void)n; (void)out; (void)cap; (void)to; *got = 0; return 0;
}
int arlink_post(uint32_t req, const void *in, uint32_t n) { (void)req; (void)in; (void)n; return 0; }

typedef struct { double notch_s, worst_run_s, end_tip; int moves, jumps; } res_t;
// v: the tip at AFC 0 (MHz from the LO); wander: amplitude of a picture-dependent tip wander (MHz, 8 s period);
// lev: levels found; secs: run length
static res_t run_j(double v, double wander, int lev, double secs, double jit) {
    res_t r = {0};
    ardsp_stats_t st; memset(&st, 0, sizeof st);
    for (int i = 0; i < 40; i++) { st.lev_ok = 0; afc_tick(&st, 0); }   // (the function's own counters back to rest)
    afc_khz = 0; afc_err = 0; afc_moves = afc_jumps = 0;
    double run_s = 0;
    for (int i = 0; i < (int)(secs / 0.05); i++) {
        const double tip = v + afc_khz / 1000.0 + wander * sin(2 * M_PI * i * 0.05 / 8.0);
        const int on_notch = fabs(tip) < 0.3;
        const double nz = jit * (((i * 7919 + 13) % 101) / 50.0 - 1.0);    // (the tip's measurement: +-jit, spread evenly)
        st.lev_ok = lev; st.sync_mhz = tip + nz; st.locked = lev;
        const int pic = lev && (!on_notch || i % 4 == 0);
        if (on_notch && lev) { r.notch_s += 0.05; run_s += 0.05; if (run_s > r.worst_run_s) r.worst_run_s = run_s; } else run_s = 0;
        afc_tick(&st, pic);
    }
    r.end_tip = v + afc_khz / 1000.0; r.moves = afc_moves; r.jumps = afc_jumps;
    return r;
}
static res_t run(double v, double wander, int lev, double secs) { return run_j(v, wander, lev, secs, 0); }
static void show(const char *what, res_t r) {
    printf("  %-46s on the notch %5.2f s (longest %5.2f s), tip at the end %+.2f MHz, moves %d (%d at once)\n", what, r.notch_s, r.worst_run_s, r.end_tip, r.moves, r.jumps);
}

int main(void) {
    dsp = ardsp_new(8.4e6, NULL, NULL, NULL);
    if (!dsp) { printf("FAIL: no demodulator\n"); return 1; }
    sweep_ok = 1; cur_khz = 5658000; es_on = 1; afc_on = 1;
    if (!freopen("/dev/null", "w", stderr)) return 1;
    // the rule before (printed, not checked)
    const double zone = afc_zone; const int amax = afc_max;
    afc_zone = 0; afc_max = 1500;
    printf("afc_test: the rule before (300 kHz a move, picture flag needed, +-1.5 MHz):\n");
    show("tester's VTX (tip -0.90 at AFC 0), 60 s", run(-0.90, 0, 1, 60));
    show("tip on the notch at the start (+0.10), 60 s", run(0.10, 0, 1, 60));
    show("needs +2.4 MHz (tip -1.75), 60 s", run(-1.75, 0, 1, 60));
    show("owner's VTX, picture wander +-0.25 MHz, 60 s", run(afc_wide, 0.25, 1, 60));
    show("tester's VTX, picture wander +-0.4 MHz, 60 s", run(-0.90, 0.4, 1, 60));
    afc_zone = zone; afc_max = amax;
    printf("afc_test: now:\n");
    res_t r = run(-0.90, 0, 1, 60); show("tester's VTX (tip -0.90 at AFC 0), 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && fabs(r.end_tip - afc_wide) < 0.2, "tester's VTX: longest %.2f s on the notch (limit 0.3), end tip %+.2f", r.worst_run_s, r.end_tip);
    r = run(0.10, 0, 1, 60); show("tip on the notch at the start (+0.10), 60 s", r);
    CHECK(r.notch_s <= 1.0 && fabs(r.end_tip - afc_wide) < 0.2, "start on the notch: %.2f s on it (limit 1.0), end tip %+.2f", r.notch_s, r.end_tip);
    r = run(-0.10, 0, 1, 60); show("tip on the notch at the start (-0.10), 60 s", r);
    CHECK(r.notch_s <= 1.0 && fabs(r.end_tip - afc_wide) < 0.2, "start on the notch (-0.10): %.2f s on it (limit 1.0), end tip %+.2f", r.notch_s, r.end_tip);
    r = run(afc_wide - 2.4, 0, 1, 60); show("needs +2.4 MHz (tip 2.4 MHz below the target), 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && fabs(r.end_tip - afc_wide) < 0.2, "needs +2.4 MHz: longest %.2f s on the notch, end tip %+.2f", r.worst_run_s, r.end_tip);
    // (a VTX on the other side of the LO from the target: the owner's, tip +0.65 at AFC 0, with the target below the LO
    // (bench 2026-12-07 afctgt: one move of -1.4 MHz at 2 s); or one 0.8 MHz below the LO with the target above it)
    const double other = afc_wide > 0 ? -0.80 : 0.65;
    r = run(other, 0, 1, 60); show("the other side of the LO at AFC 0, 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && r.moves <= 2 && fabs(r.end_tip - afc_wide) < 0.2, "other side: longest %.2f s on the notch, %d moves, end tip %+.2f", r.worst_run_s, r.moves, r.end_tip);
    r = run(other, 0.25, 1, 60); show("the other side, picture wander +-0.25 MHz, 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && fabs(r.end_tip - afc_wide) < 0.45, "other side with wander: longest %.2f s on the notch, end tip %+.2f", r.worst_run_s, r.end_tip);
    r = run(afc_wide, 0, 1, 60); show("owner's VTX (tip at the target), 60 s", r);
    CHECK(r.moves == 0, "owner's VTX: %d moves (want 0)", r.moves);
    r = run(afc_wide, 0.25, 1, 60); show("owner's VTX, picture wander +-0.25 MHz, 60 s", r);
    CHECK(r.notch_s == 0, "owner's VTX with wander: %.2f s on the notch (want 0)", r.notch_s);
    r = run(-0.90, 0.4, 1, 60); show("tester's VTX, picture wander +-0.4 MHz, 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && r.notch_s <= 1.5, "tester's VTX with wander: %.2f s on the notch, longest %.2f s (limits 1.5, 0.3)", r.notch_s, r.worst_run_s);
    r = run_j(-0.34, 0, 1, 60, 0.03); show("tip at the zone's edge (-0.34 +-0.03), 60 s", r);
    CHECK(r.moves >= 1 && fabs(r.end_tip - afc_wide) < 0.2, "zone edge (bench 2026-12-07): %d moves, end tip %+.2f", r.moves, r.end_tip);
    r = run_j(afc_wide, 0.25, 1, 60, 0.03); show("owner's VTX, wander +-0.25, tip read +-0.03, 60 s", r);
    CHECK(r.notch_s == 0, "owner's VTX with wander and jitter: %.2f s on the notch (want 0)", r.notch_s);
    r = run(0.10, 0, 0, 60); show("no levels (noise), tip reading +0.10, 60 s", r);
    CHECK(r.moves == 0, "noise: %d moves (want 0)", r.moves);
    // the targets: below the LO too (aa_set_afc_target; 0 keeps)
    const double w0 = afc_wide, n0 = afc_narrow;
    aa_set_afc_target(-0.8, 0); CHECK(afc_wide == -0.8 && afc_narrow == n0, "aa_set_afc_target(-0.8, 0): wide %+.2f narrow %+.2f", afc_wide, afc_narrow);
    aa_set_afc_target(0, 0); CHECK(afc_wide == -0.8 && afc_narrow == n0, "aa_set_afc_target(0, 0) changed something: wide %+.2f", afc_wide);
    aa_set_afc_target(0.65, 2.65); CHECK(afc_wide == 0.65 && afc_narrow == 2.65, "aa_set_afc_target(0.65, 2.65): wide %+.2f narrow %+.2f", afc_wide, afc_narrow);
    afc_wide = w0; afc_narrow = n0;
    printf("afc_test: %s (%d failed)\n", fails ? "FAIL" : "ok", fails);
    return fails ? 1 : 0;
}
