// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The LO AFC against the receiver's notch at its LO (make apptest). aa_engine.c is compiled in here with a stand-in for
// the radio library (as narrow_test.c). A model of the loop, 50 ms ticks as the gain thread's: the tracked sync tip
// is the transmitter's own place plus the AFC offset (plus a picture-dependent wander), and the picture flag breaks
// while the tip is within 0.3 MHz of the LO (on 1 tick in 4: what the tester's capture of 2026-12-07 showed, 10-20
// lock losses a second); the same while the blanking level (1.31 MHz below the tip) is within 0.3 MHz of it. Checked,
// with the endless step's timing (mode 59), the rules of 2026-12-08 (sessions/2026-12-08/afcsag):
//  - the testers' VTXs (tip -0.9 / -0.8 / -0.76 MHz at AFC 0, below the LO): they stay below (target -0.8), never on
//    the notch, at most one small move; fades that dip the tip reading 0.6 MHz toward the LO for 0.35 s at 8 dB less
//    C/N: no trap move (0469544 jumped into the blanking zone and stayed there: printed);
//  - the owner's VTX (tip at +0.65): no move; with fades: no move; with 0.6 s dips at full C/N: no move; with a picture
//    wander: no more time with the tip or the blanking level on the notch than 0469544;
//  - a tip that starts on the notch takes the side it is on and is out within ~1 s; far below / far above: to the
//    side's target without touching the notch (above: the blanking zone briefly);
//  - the carrier moving up by 0.55 MHz (blanking onto the notch): back within 1.5 s without the picture flag; moving to
//    the other side of the LO for good: that side's target, no crossing;
//  - the zone's edge (-0.34 +-0.03, bench 2026-12-07) is left; no levels found (noise): no move; a forced target
//    below the LO (AA_AFC_WIDE=-0.8) with the owner's VTX: one move across; the setter.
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

typedef struct { double notch_s, worst_run_s, blank_s, any_s, end_tip, max_tip, min_tip; int moves, jumps; } res_t;
// a run of the loop: v = the tip at AFC 0 (MHz from the LO); wander = a picture-dependent tip wander (MHz, 8 s period);
// lev = levels found; jit = the tip reading's spread (+-); fades: every fade_p s for fade_l s the tip READING dips by
// fade_d MHz (the carrier stays) and the C/N by fade_cn dB; step_t / step_v: at step_t s the VTX's tip at AFC 0 becomes
// step_v. The picture flag breaks while the tip (or the blanking level, 1.31 MHz below it) is within 0.3 MHz of the
// LO, on 3 ticks in 4 (the testers' logs: 10 - 60 lock losses a second)
typedef struct { double v, wander, jit, secs, fade_p, fade_l, fade_d, fade_cn, step_t, step_v; int lev; } run_t;
static res_t run_r(run_t c) {
    res_t r = {0}; r.max_tip = -99; r.min_tip = 99;
    ardsp_stats_t st; memset(&st, 0, sizeof st);
    for (int i = 0; i < 40; i++) { st.lev_ok = 0; afc_tick(&st, 0); }   // (the function's own counters back to rest)
    afc_khz = 0; afc_err = 0; afc_moves = afc_jumps = afc_flips = 0; afc_reside();
    double run_s = 0;
    for (int i = 0; i < (int)(c.secs / 0.05); i++) {
        const double t = i * 0.05, v = c.step_t > 0 && t >= c.step_t ? c.step_v : c.v;
        const double tip = v + afc_khz / 1000.0 + c.wander * sin(2 * M_PI * t / 8.0);
        const int on_notch = fabs(tip) < 0.3, on_blank = fabs(tip - 1.31) < 0.3;
        const int fade = c.fade_p > 0 && fmod(t, c.fade_p) >= c.fade_p - c.fade_l;
        const double nz = c.jit * (((i * 7919 + 13) % 101) / 50.0 - 1.0);    // (the tip's measurement: +-jit, spread evenly)
        st.lev_ok = c.lev; st.sync_mhz = tip + nz - (fade ? c.fade_d : 0); st.locked = c.lev; st.cn_db = 30.0 - (fade ? c.fade_cn : 0);
        const int pic = c.lev && (!(on_notch || on_blank) || i % 4 == 0);
        if (c.lev && t > 2.0) { if (tip > r.max_tip) r.max_tip = tip; if (tip < r.min_tip) r.min_tip = tip; }
        if (on_notch && c.lev) { r.notch_s += 0.05; run_s += 0.05; if (run_s > r.worst_run_s) r.worst_run_s = run_s; } else run_s = 0;
        if (on_blank && c.lev) r.blank_s += 0.05;
        if ((on_notch || on_blank) && c.lev) r.any_s += 0.05;
        afc_tick(&st, pic);
    }
    r.end_tip = (c.step_t > 0 ? c.step_v : c.v) + afc_khz / 1000.0; r.moves = afc_moves; r.jumps = afc_jumps;
    return r;
}
static res_t run_j(double v, double wander, int lev, double secs, double jit) { return run_r((run_t){.v = v, .wander = wander, .lev = lev, .secs = secs, .jit = jit}); }
static res_t run(double v, double wander, int lev, double secs) { return run_j(v, wander, lev, secs, 0); }
static void show(const char *what, res_t r) {
    printf("  %-52s notch %5.2f s (longest %4.2f), blanking %5.2f s, either %5.2f s, tip %+.2f .. %+.2f, end %+.2f MHz, moves %d (%d at once)\n", what, r.notch_s, r.worst_run_s, r.blank_s, r.any_s,
           r.min_tip, r.max_tip, r.end_tip, r.moves, r.jumps);
}
#define NEAR(x, y) (fabs((x) - (y)) < 0.2)

int main(void) {
    dsp = ardsp_new(8.4e6, NULL, NULL, NULL);
    if (!dsp) { printf("FAIL: no demodulator\n"); return 1; }
    sweep_ok = 1; cur_khz = 5658000; es_on = 1; afc_on = 1;
    if (!freopen("/dev/null", "w", stderr)) return 1;
    // the rules before (printed, not checked)
    const double zone = afc_zone; const int amax = afc_max, ticks = afc_trap_ticks; const double fdb = afc_fade_db;
    afc_side_on = 0; afc_bzone = 0; afc_fade_db = 0; afc_trap_ticks = 5;
    printf("afc_test: 0469544 (+0.65 always, trap 5 ticks on the last reading, no blanking zone):\n");
    show("second tester's VTX (-0.76), fades dip the reading 0.6 MHz", run_r((run_t){.v = -0.76, .lev = 1, .secs = 60, .fade_p = 6, .fade_l = 0.35, .fade_d = 0.6, .fade_cn = 8}));
    show("owner's VTX, the carrier up to +1.20 at 20 s", run_r((run_t){.v = 0.65, .lev = 1, .secs = 60, .step_t = 20, .step_v = 1.20}));
    const res_t wb = run(0.65, 0.25, 1, 60), wj0 = run_j(0.65, 0.25, 1, 60, 0.03), t0 = run(-0.90, 0.4, 1, 60);
    show("owner's VTX, picture wander +-0.25 MHz, 60 s", wb);
    show("owner's VTX, wander +-0.25, tip read +-0.03, 60 s", wj0);
    show("first tester's VTX, picture wander +-0.4 MHz, 60 s", t0);
    afc_zone = 0; afc_max = 1500;
    printf("afc_test: beta5 (300 kHz a move, picture flag needed, +-1.5 MHz):\n");
    show("tester's VTX (tip -0.90 at AFC 0), 60 s", run(-0.90, 0, 1, 60));
    show("tip on the notch at the start (+0.10), 60 s", run(0.10, 0, 1, 60));
    show("owner's VTX, picture wander +-0.25 MHz, 60 s", run(afc_wide, 0.25, 1, 60));
    afc_zone = zone; afc_max = amax; afc_side_on = 1; afc_bzone = 1; afc_fade_db = fdb; afc_trap_ticks = ticks;
    printf("afc_test: now (side of the LO kept, fade-proof trap, blanking zone):\n");
    res_t r = run(-0.90, 0, 1, 60); show("first tester's VTX (tip -0.90 at AFC 0), 60 s", r);
    CHECK(r.notch_s == 0 && r.max_tip < -0.35 && NEAR(r.end_tip, afc_below) && r.moves <= 1, "first tester's VTX: %.2f s on the notch, tip up to %+.2f, end %+.2f, %d moves", r.notch_s, r.max_tip, r.end_tip, r.moves);
    r = run(-0.80, 0, 1, 60); show("contributor's VTX (-0.80), 60 s", r);
    CHECK(r.moves == 0, "contributor's VTX: %d moves (want 0)", r.moves);
    r = run_r((run_t){.v = -0.76, .lev = 1, .secs = 120, .fade_p = 6, .fade_l = 0.35, .fade_d = 0.6, .fade_cn = 8}); show("second tester's VTX (-0.76), fades dip the reading 0.6 MHz", r);
    CHECK(r.jumps == 0 && r.notch_s == 0 && r.blank_s == 0 && r.max_tip < -0.35, "second tester's VTX with fades: %d jumps, %.2f s tip / %.2f s blanking on the notch, tip up to %+.2f", r.jumps, r.notch_s, r.blank_s, r.max_tip);
    r = run_r((run_t){.v = 0.65, .lev = 1, .secs = 120, .fade_p = 4, .fade_l = 0.35, .fade_d = 0.5, .fade_cn = 8}); show("owner's VTX, fades dip the reading to +0.15", r);
    CHECK(r.moves == 0, "owner's VTX with fades: %d moves (want 0)", r.moves);
    r = run_r((run_t){.v = 0.65, .lev = 1, .secs = 120, .fade_p = 4, .fade_l = 0.6, .fade_d = 0.5, .fade_cn = 0}); show("owner's VTX, 0.6 s dips to +0.15 at full C/N", r);
    CHECK(r.moves == 0, "owner's VTX, short dips at full C/N: %d moves (want 0)", r.moves);
    r = run(0.10, 0, 1, 60); show("tip on the notch at the start (+0.10), 60 s", r);
    CHECK(r.notch_s <= 1.1 && NEAR(r.end_tip, afc_wide), "start on the notch (+0.10): %.2f s on it (limit 1.1), end %+.2f", r.notch_s, r.end_tip);
    r = run(-0.10, 0, 1, 60); show("tip on the notch at the start (-0.10), 60 s", r);
    CHECK(r.notch_s <= 1.1 && NEAR(r.end_tip, afc_below), "start on the notch (-0.10): %.2f s on it (limit 1.1), end %+.2f", r.notch_s, r.end_tip);
    r = run(-2.40, 0, 1, 60); show("far below (-2.40 at AFC 0), 60 s", r);
    CHECK(r.notch_s == 0 && r.max_tip < -0.35 && NEAR(r.end_tip, afc_below), "far below: %.2f s on the notch, tip up to %+.2f, end %+.2f", r.notch_s, r.max_tip, r.end_tip);
    r = run(2.90, 0, 1, 60); show("far above (+2.90 at AFC 0), 60 s", r);
    CHECK(r.notch_s == 0 && r.blank_s <= 2.0 && r.min_tip > 0.35 && NEAR(r.end_tip, afc_wide), "far above: %.2f s tip / %.2f s blanking on the notch, tip down to %+.2f, end %+.2f", r.notch_s, r.blank_s, r.min_tip, r.end_tip);
    r = run(afc_wide, 0, 1, 60); show("owner's VTX (tip at the target), 60 s", r);
    CHECK(r.moves == 0, "owner's VTX: %d moves (want 0)", r.moves);
    r = run(afc_wide, 0.25, 1, 60); show("owner's VTX, picture wander +-0.25 MHz, 60 s", r);
    CHECK(r.any_s <= wb.any_s + 1.0 && r.worst_run_s <= 1.0, "owner's VTX with wander: tip or blanking on the notch %.2f s (0469544: %.2f), longest tip run %.2f", r.any_s, wb.any_s, r.worst_run_s);
    r = run_j(afc_wide, 0.25, 1, 60, 0.03); show("owner's VTX, wander +-0.25, tip read +-0.03, 60 s", r);
    CHECK(r.any_s <= wj0.any_s + 1.0 && r.worst_run_s <= 1.0, "owner's VTX with wander and jitter: tip or blanking on the notch %.2f s (0469544: %.2f), longest tip run %.2f", r.any_s, wj0.any_s, r.worst_run_s);
    r = run_r((run_t){.v = 0.65, .lev = 1, .secs = 60, .step_t = 20, .step_v = 1.20}); show("owner's VTX, the carrier up to +1.20 at 20 s", r);
    CHECK(r.blank_s <= 1.5 && NEAR(r.end_tip, afc_wide) && r.notch_s == 0, "blanking zone: %.2f s blanking on the notch (limit 1.5), end %+.2f", r.blank_s, r.end_tip);
    r = run_r((run_t){.v = 0.65, .lev = 1, .secs = 60, .step_t = 20, .step_v = -0.60}); show("owner's VTX, the carrier down to -0.60 at 20 s", r);
    CHECK(afc_flips == 1 && NEAR(r.end_tip, afc_below) && r.notch_s == 0, "the other side for good: %d side changes, end %+.2f, %.2f s on the notch", afc_flips, r.end_tip, r.notch_s);
    r = run_j(-0.34, 0, 1, 60, 0.03); show("tip at the zone's edge (-0.34 +-0.03), 60 s", r);
    CHECK(r.moves >= 1 && NEAR(r.end_tip, afc_below) && r.max_tip < 0, "zone edge (bench 2026-12-07): %d moves, end %+.2f, tip up to %+.2f", r.moves, r.end_tip, r.max_tip);
    r = run(-0.90, 0.4, 1, 60); show("first tester's VTX, picture wander +-0.4 MHz, 60 s", r);
    CHECK(r.any_s <= t0.any_s + 0.5 && r.worst_run_s <= 1.0, "first tester's VTX with wander: tip or blanking on the notch %.2f s (0469544: %.2f), longest %.2f", r.any_s, t0.any_s, r.worst_run_s);
    r = run(0.10, 0, 0, 60); show("no levels (noise), tip reading +0.10, 60 s", r);
    CHECK(r.moves == 0, "noise: %d moves (want 0)", r.moves);
    // a target forced below the LO (AA_AFC_WIDE=-0.8: no side rule) with the owner's VTX: one move across
    const double w1 = afc_wide; afc_wide = -0.8;
    r = run(0.65, 0, 1, 60); show("target forced to -0.8, owner's VTX, 60 s", r);
    CHECK(r.worst_run_s <= 0.3 && r.moves <= 2 && NEAR(r.end_tip, -0.8), "forced -0.8: longest %.2f s on the notch, %d moves, end %+.2f", r.worst_run_s, r.moves, r.end_tip);
    afc_wide = w1;
    // the targets: below the LO too (aa_set_afc_target; 0 keeps)
    const double w0 = afc_wide, n0 = afc_narrow;
    aa_set_afc_target(-0.8, 0); CHECK(afc_wide == -0.8 && afc_narrow == n0, "aa_set_afc_target(-0.8, 0): wide %+.2f narrow %+.2f", afc_wide, afc_narrow);
    aa_set_afc_target(0, 0); CHECK(afc_wide == -0.8 && afc_narrow == n0, "aa_set_afc_target(0, 0) changed something: wide %+.2f", afc_wide);
    aa_set_afc_target(0.65, 2.65); CHECK(afc_wide == 0.65 && afc_narrow == 2.65, "aa_set_afc_target(0.65, 2.65): wide %+.2f narrow %+.2f", afc_wide, afc_narrow);
    afc_wide = w0; afc_narrow = n0;
    printf("afc_test: %s (%d failed)\n", fails ? "FAIL" : "ok", fails);
    return fails ? 1 : 0;
}
