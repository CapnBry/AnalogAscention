// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The reception log (engine/aa_rxlog.c) on the PC: 10 s of synthetic frames and fields at the real rates (2600 frames
// and 60 fields a second, run as fast as possible), antenna A fading every 0.5 s; checks the file: header, one line per
// field after the first, 27 columns, the fades and the late decisions seen, the options line, the size per minute.
//   make rxlogtest   (writes build/rxlog_test.csv; tools/rxlog_stats.py reads it)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include "../aa_rxlog.h"

static void opts(char *b, size_t n) { snprintf(b, n, "diversity FRAME, test"); }

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "build/rxlog_test.csv";
    if (rxl_start(path, "synthetic", "test", opts)) { fprintf(stderr, "rxlog_test: cannot start %s\n", path); return 1; }
    uint8_t h[46]; aa_rxlog_snap_t s; memset(&s, 0, sizeof s);
    const int fields = 600; int ch = 0;
    for (int fi = 0; fi < fields; fi++) {
        for (int k = 0; k < 43; k++) {                       // ~2600 frames a second / 60 fields
            const double t = (fi * 43 + k) / 2600.0;
            const double fa = fmod(t, 0.5) < 0.02 ? 0.1 : 1.0;  // antenna A 20 dB down for 20 ms every 0.5 s
            const unsigned sa = (unsigned)(400 * fa), sb = 300;
            memset(h, 0, sizeof h);
            h[26] = (uint8_t)ch; h[36] = (uint8_t)sa; h[37] = (uint8_t)(sa >> 8); h[38] = (uint8_t)sb; h[39] = (uint8_t)(sb >> 8);
            rxl_frame(h);
            if (ch ? 4 * sa > 5 * sb : 4 * sb > 5 * sa) ch ^= 1;   // (the radio's rule, decided a frame late)
            s.frames++; s.lines += 210; s.linesb += ch ? 210 : 0;
        }
        s.field = (uint64_t)fi; s.locked = 1; s.cn_db = 25; s.amp = 50; s.gain = 30; s.hs_lines += 262; s.hs_sync += 260; s.sync_mhz = 0.65f; s.afc_khz = 300;
        rxl_field(&s);
        if (fi == 300) rxl_options_changed();
        if (fi % 60 == 0) usleep(20000);                     // (let the writer run now and then, as on the box)
    }
    usleep(300000);
    rxl_stop();
    FILE *f = fopen(path, "r"); if (!f) return 1;
    char ln[1024]; int nh = 0, nopt = 0, nd = 0, bad = 0; long bytes = 0; double fade = 0, late = 0;
    while (fgets(ln, sizeof ln, f)) {
        bytes += (long)strlen(ln);
        if (ln[0] == '#') { nh++; if (!strncmp(ln, "# options:", 10)) nopt++; continue; }
        if (!strncmp(ln, "t_s,", 4)) continue;
        int c = 1; for (char *q = ln; *q; q++) c += *q == ',';
        if (c != 27) bad++;
        double v[27] = {0}; char *q = ln;
        for (int i = 0; i < 27 && q; i++) { v[i] = atof(q); q = strchr(q, ','); if (q) q++; }
        fade += v[17]; if (v[20] >= 0) late += v[20]; nd++;
    }
    fclose(f);
    const double per_min = bytes * 60.0 / (fields / 60.0);
    printf("rxlog_test: %d data lines (want %d), %d with the wrong number of columns, %d header lines, %d options lines (want 2), "
           "fade A %.2f %% (want about 4), late %.2f %%, %.0f kB a minute\n", nd, fields - 1, bad, nh, nopt, fade / (nd ? nd : 1), late / (nd ? nd : 1), per_min / 1024);
    const int ok = nd == fields - 1 && !bad && nopt == 2 && fade / nd > 2 && fade / nd < 6 && per_min < 1024 * 1024;
    printf("rxlog_test: %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
