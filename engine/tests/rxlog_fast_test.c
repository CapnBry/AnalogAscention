// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The reception log's fast-decoder columns (engine/aa_rxlog.c, rxl_start2 with fast_cols): 30 columns a line, the
// columns' names, held_rows as a difference, sync_miss_run / sync_miss_line as handed over (-1 stays -1), and running
// totals that go back - the decoder started again, a found pulse counted before its line - give no 2^64 values:
// coasted 0 there, hsync_pct at most 100.
//   make rxlogtest   (writes build/rxlog_fast_test.csv; tools/rxlog_stats.py reads it)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../aa_rxlog.h"

static void opts(char *b, size_t n) { snprintf(b, n, "diversity FRAME, test of the fast decoder's columns"); }

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "build/rxlog_fast_test.csv";
    if (rxl_start2(path, "synthetic", "test", opts, 1)) { fprintf(stderr, "rxlog_fast_test: cannot start %s\n", path); return 1; }
    aa_rxlog_snap_t s; memset(&s, 0, sizeof s);
    const int fields = 300;
    for (int fi = 0; fi < fields; fi++) {
        s.field = (uint64_t)fi; s.locked = 1; s.cn_db = 28; s.amp = 50; s.gain = 40; s.frames += 61; s.lines += 262 * 8; s.sync_mhz = -0.9f; s.afc_khz = -700;
        // the decoder's counts: 262 lines a field; every other field a run of 23 lines from field line 6 without a pulse
        const int miss = fi & 1 ? 23 : 3;
        s.hs_lines += 262; s.hs_sync += (uint64_t)(262 - miss); s.coasted = s.hs_lines - s.hs_sync;
        s.miss_run = fi & 1 ? 23 : 3; s.miss_run_line = fi & 1 ? 6 : 4;
        s.held_rows += fi % 10 == 0 ? 12 : 0;
        if (fi == 100) { s.hs_sync += 4; s.coasted = s.hs_lines - s.hs_sync; }                     // (pulses counted before their lines: lines less pulses went back, as in a flight log of 0.1.0-beta8)
        if (fi == 200) { s.hs_lines = 100; s.hs_sync = 90; s.coasted = 10; s.held_rows = 0; }    // (the decoder started again: its totals from 0)
        if (fi == 250) { s.miss_run = -1; s.miss_run_line = -1; }                                  // (the classic decoder: not counted)
        rxl_field(&s);
        if (fi % 60 == 0) usleep(20000);
    }
    usleep(300000);
    rxl_stop();
    FILE *f = fopen(path, "r"); if (!f) return 1;
    char ln[1200]; int nd = 0, bad_cols = 0, huge = 0, hdr_ok = 0, runs_ok = 0, runs_n = 0, neg_ok = 0, hs_over = 0; long held = 0;
    while (fgets(ln, sizeof ln, f)) {
        if (ln[0] == '#') continue;
        if (!strncmp(ln, "t_s,", 4)) { hdr_ok = strstr(ln, ",afc_khz,held_rows,sync_miss_run,sync_miss_line") != NULL; continue; }
        int c = 1; for (char *q = ln; *q; q++) c += *q == ',';
        if (c != 30) { bad_cols++; continue; }
        double v[30] = {0}; char *q = ln;
        for (int i = 0; i < 30 && q; i++) { v[i] = atof(q); if (v[i] > 1e15) huge++; q = strchr(q, ','); if (q) q++; }
        if (v[7] > 100.0) hs_over++;
        held += (long)v[27];
        const int fi = (int)v[1];
        if (fi == 250) neg_ok = v[28] == -1 && v[29] == -1;
        else { runs_n++; runs_ok += (fi & 1) ? v[28] == 23 && v[29] == 6 && (v[8] == 23 || fi == 201) : v[28] == 3 && v[29] == 4 && (v[8] == 3 || fi == 100 || fi == 200); }
        nd++;
    }
    fclose(f);
    printf("rxlog_fast_test: %d data lines (want %d), %d with the wrong number of columns (want 30), header %s, values over 1e15 %d, "
           "hsync_pct over 100 %d, runs as handed over in %d of %d lines, -1 kept %s, held rows %ld (want %d)\n",
           nd, fields - 1, bad_cols, hdr_ok ? "ok" : "WRONG", huge, hs_over, runs_ok, runs_n, neg_ok ? "yes" : "NO", held, 29 * 12 - 12);
    const int ok = nd == fields - 1 && !bad_cols && hdr_ok && !huge && !hs_over && runs_ok == runs_n && neg_ok && held == 29 * 12 - 12;
    printf("rxlog_fast_test: %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
