// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Latency instrumentation, AA_LATDBG=1 (see aa_latdbg.h). Nothing here runs unless asked for.
#include "aa_latdbg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int aa_lat_on;
static aa_lat_rec_t *recs; static size_t cap; static volatile size_t used;

aa_lat_rec_t *aa_lat_new(int kind) {
    const size_t k = __atomic_fetch_add(&used, 1, __ATOMIC_RELAXED);
    if (k >= cap) return NULL;
    recs[k].kind = kind;
    return &recs[k];
}

static int cmp64(const void *a, const void *b) { const int64_t x = *(const int64_t *)a, y = *(const int64_t *)b; return x < y ? -1 : x > y; }
// percentiles (us) of one frame stage: v[j1] - v[j0] over the frames that have both
static void stage(const char *name, int j0, int j1, size_t n) {
    int64_t *d = malloc(sizeof(int64_t) * (n ? n : 1)); size_t m = 0;
    for (size_t k = 0; k < n; k++) if (recs[k].kind == AA_LAT_FRAME && recs[k].v[j0] && recs[k].v[j1]) d[m++] = recs[k].v[j1] - recs[k].v[j0];
    if (m) {
        qsort(d, m, sizeof *d, cmp64);
        fprintf(stderr, "latdbg: %-22s us: p1 %7.1f  p50 %7.1f  p90 %7.1f  p99 %7.1f  p99.9 %7.1f  max %8.1f  (%zu)\n", name,
                d[m / 100] / 1e3, d[m / 2] / 1e3, d[m * 9 / 10] / 1e3, d[m * 99 / 100] / 1e3, d[m * 999 / 1000] / 1e3, d[m - 1] / 1e3, m);
    }
    free(d);
}
static void dump(void) {
    const size_t n = used < cap ? used : cap;
    const char *fn = getenv("AA_LATDBG_FILE") ? getenv("AA_LATDBG_FILE") : "/tmp/aa-lat.bin";
    FILE *f = fopen(fn, "wb");
    if (f) { fwrite(recs, sizeof *recs, n, f); fclose(f); }
    fprintf(stderr, "latdbg: %zu records (%zu dropped, array full) -> %s\n", n, used > cap ? used - cap : 0, f ? fn : "(not written)");
    stage("read -> planned", 0, 1, n); stage("planned -> worker start", 1, 2, n); stage("worker", 2, 3, n);
    stage("worker done -> tracker", 3, 4, n); stage("tracker consume", 4, 5, n); stage("read -> consumed", 0, 5, n);
}
void aa_lat_init(void) {
    static int done; if (done) return;
    done = 1;
    const char *e = getenv("AA_LATDBG");
    if (!e || atoi(e) <= 0) return;
    const size_t mb = getenv("AA_LATDBG_MB") ? (size_t)atoi(getenv("AA_LATDBG_MB")) : 64;
    cap = (mb << 20) / sizeof *recs;
    recs = malloc(cap * sizeof *recs);
    if (!recs) { cap = 0; return; }
    memset(recs, 0, cap * sizeof *recs);              // (touched now: no page faults in the threads it measures)
    atexit(dump);
    aa_lat_on = atoi(e);
    fprintf(stderr, "latdbg: on, room for %zu records\n", cap);
}
