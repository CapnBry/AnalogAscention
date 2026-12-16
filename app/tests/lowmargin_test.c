// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// LOW DELAY's margin from the rows' lateness (app/lowmargin.c) on the PC:
//   cc -O2 -o lowmargin_test app/tests/lowmargin_test.c app/lowmargin.c -lm && ./lowmargin_test   (make apptest)
// PAL fields (20 ms) whose latest rows fall 0.6 ms behind their first rows' place (the fast decoder on the box), and
// the disturbances seen on the box (2026-12-16, e6p B2: a channel blip that read 5 - 10 ms of lateness while Refresh
// Sync was still in step, and a jump of 150 field numbers): none of their lateness may enter the margin; a real late
// field in a steady picture lifts it, and it comes down by itself one window later.
#include "../lowmargin.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("  FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static lm_t m;
static lm_field_t f;
static double margin;                                // the margin in use (ns), as app/main.c keeps it
static const int64_t P = 20000000;                   // PAL field
// n more fields: lateness `need` (ns), first row `jump` (ns) off the median; the rest of f as set
static void run(int n, double need, double jump) {
    for (int i = 0; i < n; i++) {
        f.t_ns += P; f.no++;
        f.med = 3e6; f.s0 = f.med + jump; f.nmed = 5; f.fmin = f.med - need;
        double v; if (lm_field(&m, &f, &v)) margin = v;
    }
}
static void start(int fast) {
    lm_init(&m, fast); memset(&f, 0, sizeof f);
    f.t_ns = 1000000000; f.no = 100; f.mode_gen = 1; f.pal = 1; f.pic_locked = 1; f.sync_on = 1; f.in_step = 1;
    margin = 3000e3;                                 // (main.c: the margin to start from, AA_LOW_FAST)
}
#define MS(x) ((x) / 1e6)

int main(void) {
    printf("LOW DELAY's margin (fast sizing: the most of the last 1500 fields + 0.5 ms, at least 1 ms)\n");
    // steady picture
    start(1); run(1500, 0.6e6, 0);
    printf("  steady, 30 s: margin %.2f ms\n", MS(margin));
    CHECK(fabs(margin - 1.15e6) < 1, "steady: 0.6 ms lateness -> 1.15 ms (got %.2f)", MS(margin));
    const double steady = margin;

    // a channel blip as on the box: first rows jump, fields 5 - 10 ms late, Refresh Sync still in step
    run(10, 9e6, 16e6); run(5, 9e6, 0); run(10, 5e6, -5e6); run(3, 8e6, 8e6);
    printf("  channel blip (Refresh Sync in step through it): margin %.2f ms\n", MS(margin));
    CHECK(margin == steady, "blip: no lateness enters (got %.2f)", MS(margin));
    run(50, 0.6e6, 0);
    printf("  1 s after the blip: margin %.2f ms\n", MS(margin));
    CHECK(margin == steady, "1 s after the blip: the margin from before (got %.2f)", MS(margin));

    // the first fields of a fade (first rows still in place, rows late), then the break: held back, dropped
    run(3, 7e6, 0); run(1, 7e6, 12e6); run(100, 0.6e6, 0);
    CHECK(margin == steady, "a fade's first fields: dropped with the break (got %.2f)", MS(margin));

    // fields lost (the box: +150 field numbers), late fields after it
    f.no += 150; run(5, 5e6, 0); run(100, 0.6e6, 0);
    CHECK(margin == steady, "fields lost: the late fields after it kept out (got %.2f)", MS(margin));

    // NO SIGNAL for 3 s (the picture's lock lost; the fields are snow), then the picture back
    f.pic_locked = 0; run(150, 9e6, 3e6); f.pic_locked = 1; run(5, 6e6, 0); run(50, 0.6e6, 0);
    printf("  NO SIGNAL 3 s, 1 s after the picture is back: margin %.2f ms\n", MS(margin));
    CHECK(margin == steady, "NO SIGNAL: kept out (got %.2f)", MS(margin));

    // Refresh Sync pulling in (a lock loss): the phase moves, the lateness read is the lock's motion
    f.in_step = 0; run(100, 4e6, 0.8e6); f.in_step = 1; run(50, 0.6e6, 0);
    CHECK(margin == steady, "Refresh Sync not in step: kept out (got %.2f)", MS(margin));
    // Refresh Sync off: in step does not matter
    f.sync_on = 0; f.in_step = 0; run(100, 0.6e6, 0); f.sync_on = 1; f.in_step = 1;

    // a mode change, a standard change
    f.mode_gen++; run(3, 6e6, 0); run(100, 0.6e6, 0);
    CHECK(margin == steady, "mode change: kept out (got %.2f)", MS(margin));
    f.pal = 0; run(3, 6e6, 0); f.pal = 1; run(3, 6e6, 0); run(100, 0.6e6, 0);
    CHECK(margin == steady, "standard change: kept out (got %.2f)", MS(margin));
    printf("  disturbances kept out %lu, fields held back and dropped %lu\n", m.dist, m.dropped);

    // a real late field in a steady picture (a stall of the receiver: 63 rows late, the first row in place)
    run(1, 4e6, 0); run(5, 0.6e6, 0);
    printf("  a stall in a steady picture (4 ms): margin %.2f ms\n", MS(margin));
    CHECK(fabs(margin - 4.55e6) < 1, "a real stall lifts the margin (got %.2f, wanted 4.55)", MS(margin));
    // ... and it comes down by itself: the window, 1500 fields = 30 s
    run(1400, 0.6e6, 0);
    CHECK(margin > 4e6, "still up 28 s later (got %.2f)", MS(margin));
    run(150, 0.6e6, 0);
    printf("  31 s after the stall: margin %.2f ms\n", MS(margin));
    CHECK(margin == steady, "down by itself one window later (got %.2f)", MS(margin));

    // the classic sizing keeps its 3600 fields (72 s) and 2 ms floor
    start(0); run(3600, 0.6e6, 0); run(1, 4e6, 0); run(10, 0.6e6, 0);
    CHECK(fabs(margin - 4.55e6) < 1, "classic: the stall counts (got %.2f)", MS(margin));
    run(3500, 0.6e6, 0); CHECK(margin > 4e6, "classic: still up 70 s later (got %.2f)", MS(margin));
    run(200, 0.6e6, 0); CHECK(fabs(margin - 2e6) < 1, "classic: down after 72 s to the 2 ms floor (got %.2f)", MS(margin));

    // the start: nothing until 100 fields have counted (1 s quiet after the first field + 5 held + 100)
    start(1); run(150, 0.6e6, 0);
    CHECK(margin == 3000e3, "start: the margin to start from until 100 fields counted (got %.2f)", MS(margin));
    run(10, 0.6e6, 0);
    CHECK(fabs(margin - 1.15e6) < 1, "start: following after 100 fields (got %.2f)", MS(margin));

    // the window without the gate (lm_need): a 10 ms reading is the 10 ms limit
    start(1); for (int i = 0; i < 200; i++) lm_need(&m, 0.6e6, &margin);
    lm_need(&m, 12e6, &margin); CHECK(fabs(margin - 10e6) < 1, "lm_need: at most 10 ms (got %.2f)", MS(margin));

    printf("lowmargin_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
