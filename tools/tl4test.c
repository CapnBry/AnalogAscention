// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// tl4test: the wide DMA timeline (engine/dma_tl4) over a recording of AADR records with level-3 AAD1 frames.
//   tl4test REC.bin [OUT.k] [skip] [frames]
// Prints the layer's statistics and its speed; OUT.k: one byte per read, the native samples from the read before.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "dma_tl4.h"
// one call's records: OUT.k gets the native samples from the read before; the records are checked against their
// contract (reads consecutive across calls but at a cold start; gap[0] = nat0 - the last native index - 1)
static double angd; static long angn;               // ang against atan2 of the reads themselves (no DC): a check of its alignment
static void put(const dtl4_out_t *o, FILE *out, long long *lastnat, long long *nextsrc, int *have, long *badsrc, long *badgap) {
    long long nat = o->nat0;
    for (int i = 1; i < o->n; i++) {
        const double xr = (signed char)(o->x[i] & 255), xi = (signed char)(o->x[i] >> 8), pr = (signed char)(o->x[i - 1] & 255), pi = (signed char)(o->x[i - 1] >> 8);
        const double a = atan2(xi * pr - xr * pi, xr * pr + xi * pi) * 32768.0 / M_PI; double d = fabs(a - o->ang[i]); if (d > 32768) d = 65536 - d;
        angd += d; angn++;
    }
    if (o->n && *have && o->conf[0] && (o->src0 != *nextsrc || o->gap[0] != nat - *lastnat - 1)) { if (o->src0 != *nextsrc) (*badsrc)++; else (*badgap)++; }
    for (int i = 0; i < o->n; i++) {
        if (i) nat += 1 + o->gap[i];
        const long long d = *have ? nat - *lastnat : 0; const unsigned char c = (unsigned char)(d > 255 ? 255 : d);
        if (out) fwrite(&c, 1, 1, out);
        *lastnat = nat; *have = 1;
    }
    if (o->n) *nextsrc = o->src0 + o->n;
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "tl4test REC.bin [OUT.k] [skip] [frames]\n"); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); const long len = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc((size_t)len); if (fread(buf, 1, (size_t)len, f) != (size_t)len) return 1; fclose(f);
    FILE *out = argc > 2 && argv[2][0] != '-' ? fopen(argv[2], "wb") : NULL;
    long skip = argc > 3 ? atol(argv[3]) : 0, maxf = argc > 4 ? atol(argv[4]) : 0, nf = 0;
    dtl4_t *t = dtl4_new(); dtl4_timing(t, 1); static dtl4_out_t o; static unsigned short al[4100];
    struct timespec t0, t1; double sec = 0; long reads = 0; long long lastnat = 0, nextsrc = 0; int have = 0; long badsrc = 0, badgap = 0;
    for (long p = 0; p + 16 <= len; ) {
        unsigned ln; memcpy(&ln, buf + p + 4, 4); const unsigned char *a = buf + p + 16; const int isrec = !memcmp(buf + p, "AADR", 4); p += 16 + ln;
        if (!isrec || p > len || memcmp(a, "AAD1", 4)) continue;
        if (skip > 0) { skip--; continue; }
        dtl_in_t in; memset(&in, 0, sizeof in);
        memcpy(&in.k, a + 8, 4); memcpy(&in.first, a + 12, 4); in.level = a[27]; in.chain = a[25]; in.flags = a[26]; in.mode = a[24]; in.guard = in.level >= 3 ? a[66] | a[67] << 8 : 0;
        memcpy(&in.mcycle, a + 16, 4); memcpy(&in.items, a + 20, 4);
        const int hl = in.level >= 3 ? 78 : in.level == 2 ? 54 : 46;
        if (in.k > 4096) continue;
        if (in.level >= 4 && in.mode == 53) {          // (format level 4: units; first made the read count, as ardsp_dma_l4)
            static uint32_t lastraw, Rn; static int hv;
            const int b0 = in.chain & 1, b1 = (in.chain >> 1) & 1; if ((b0 || b1) && !(in.chain & 4)) continue;
            in.nu = 2; in.ub[0] = (unsigned char)b0; in.ub[1] = (unsigned char)b1; in.u0n = b0 ? 1008 : 2016;
            in.probes = a[72] | a[73] | a[74] | a[75];
            if (in.level >= 5) {                       // (level 5: first is the read count R; the unit stamps as ardsp_dma_parse)
                const int r[2] = {a[44] | a[45] << 8, a[54] | a[55] << 8}, un[2] = {in.u0n, (int)in.k - in.u0n};
                for (int u = 0; u < 2; u++) if (r[u] != 0xffff && r[u] >= 1 && r[u] < un[u]) { in.st_j[in.nst] = (u ? in.u0n : 0) + r[u]; memcpy(&in.st_mc[in.nst], a + (u ? 50 : 46), 4); in.nst++; }
                in.nx_ok = 0;
                if (in.chain & 0x80) { const int rn = a[62] | a[63] << 8; if ((rn & 0x7fff) >= 1 && (rn & 0x7fff) < 2016) { in.nx_ok = 1; in.nx_b = (unsigned char)(rn >> 15); in.nx_j = (int)in.k + (rn & 0x7fff); memcpy(&in.nx_mc, a + 68, 4); } }   // (image dd8: the next frame's unit-0 stamp, as ardsp_dma_parse)
                if (in.level >= 8) {                   // (level 8: the dense stamps after the samples, merged in read order, as ardsp_dma_parse)
                    const unsigned char *tb = a + 78 + 2 * in.k; const int ns = (int)ln >= 78 + 2 * (int)in.k + 2 ? tb[0] | tb[1] << 8 : 0;
                    for (int i = 0; i < ns && 78 + 2 * (int)in.k + 2 + 6 * (i + 1) <= (int)ln && in.nst < DTL_NST; i++) {
                        const unsigned char *e = tb + 2 + 6 * i; const int j = e[0] | e[1] << 8; uint32_t mc; memcpy(&mc, e + 2, 4);
                        if (j < 1 || j >= (int)in.k) continue;
                        int q = in.nst; while (q > 0 && in.st_j[q - 1] > j) { in.st_j[q] = in.st_j[q - 1]; in.st_mc[q] = in.st_mc[q - 1]; q--; }
                        if (q > 0 && in.st_j[q - 1] == j) { for (; q < in.nst; q++) { in.st_j[q] = in.st_j[q + 1]; in.st_mc[q] = in.st_mc[q + 1]; } continue; }
                        in.st_j[q] = j; in.st_mc[q] = mc; in.nst++;
                    }
                }
                if (getenv("TL4_NOST")) in.nst = 0;
            } else { const uint32_t raw = in.first; in.first = hv && raw - lastraw == 4032 ? Rn : Rn + 1000000; Rn = in.first + in.k; lastraw = raw; hv = 1; }
            in.items = 0;
            if (in.level == 7) {                       // (level 7: the counters out of the samples, as ardsp_dma_parse)
                static dtl_seg_t sg7; const int ma = a[62], mb = a[63];
                if (!(ma == 1 || ma == 2 || ma == 4 || ma == 8) || !(mb == 4 || mb == 6 || mb == 8 || mb == 12)) continue;
                const int na = 2016 / ma - 2, nb = 1008 / mb - 2, done = (a[25] & 0x40) != 0; const unsigned char *s = a + hl; int wi = 0, ri = 0, ns = 0;
                for (int u = 0; u < 2; u++) {
                    const int isb = in.ub[u], m = isb ? mb : ma, nn = isb ? nb : na;
                    if (u) in.u0n = wi;
                    for (int q = 0; q < m; q++) {
                        if (!done) { memcpy(&sg7.c[ns], s + 2 * ri, 4); memcpy(al + wi, s + 2 * (ri + 2), 2 * (size_t)nn); } else memcpy(al + wi, s + 2 * wi, 2 * (size_t)nn);
                        sg7.j[ns] = wi; sg7.f[ns] = (unsigned char)(isb | (q == 0) << 1); ns++; wi += nn; ri += nn + 2;
                    }
                }
                if (done) memcpy(sg7.c, s + 2 * wi, 4 * (size_t)ns);
                sg7.n = ns; in.k = (uint32_t)wi; in.sg = &sg7; in.nst = 0;
            }
        }
        if (!in.sg) memcpy(al, a + hl, 2 * (size_t)in.k);
        in.s = al;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
        const int n = dtl4_push(t, &in, &o);
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1); sec += (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) * 1e-9; reads += n;
        put(&o, out, &lastnat, &nextsrc, &have, &badsrc, &badgap);
        if (maxf && ++nf >= maxf) break;
    }
    dtl4_flush(t, &o); put(&o, out, &lastnat, &nextsrc, &have, &badsrc, &badgap);
    if (out) fclose(out);
    dtl4_stats_t s; dtl4_get_stats(t, &s);
    printf("frames %llu reads %llu resets %llu; long spacings %llu: 34: %llu 38: %llu 42: %llu 50: %llu 48: %llu, after 28 reads %llu\n",
           (unsigned long long)s.frames, (unsigned long long)s.reads, (unsigned long long)s.resets, (unsigned long long)s.groups, (unsigned long long)s.size[0],
           (unsigned long long)s.size[1], (unsigned long long)s.size[2], (unsigned long long)s.size[3], (unsigned long long)s.size[4], (unsigned long long)s.g28);
    printf("block changes: 96: %llu, 104-114: %llu, other: %llu; forced indices %llu; sigma %.4f turns\n", (unsigned long long)s.gap96, (unsigned long long)s.gap104,
           (unsigned long long)s.gap_other, (unsigned long long)s.back, s.sigma);
    printf("gaps:"); for (int i = 0; i < 40; i++) if (s.gaph[i]) printf(" %d: %llu", 92 + 2 * i, (unsigned long long)s.gaph[i]); printf("; lattice shifts %llu\n", (unsigned long long)s.shifts);
    printf("ang against atan2 of the reads (no DC): mean |difference| %.1f / 65536 turn\n", angd / (double)(angn ? angn : 1));
    if (badsrc || badgap) printf("RECORD ERRORS: reads not consecutive %ld, gap[0] wrong %ld\n", badsrc, badgap);
    printf("speed (CPU time): %.2f ns a read (%.1f M reads/s)\n", sec * 1e9 / (double)(reads ? reads : 1), (double)reads / sec / 1e6);
    printf("per read: evidence %.1f ns, search %.1f ns, output %.1f ns; hypotheses at a frame end %.1f, long spacings without a search %.0f %%\n", s.ns_ev / (double)s.reads, s.ns_beam / (double)s.reads, s.ns_out / (double)s.reads, (double)s.hyps / (double)s.frames, 100.0 * (double)s.coast / (double)(s.groups ? s.groups : 1));
    if (s.l5_st) printf("level-5 stamps %llu: count put right %llu, odd slot %llu, line anchored %llu, dropped %llu; units started from a stamp %llu, unstamped units put right after %llu; last residual %.2f cycles\n",
                        (unsigned long long)s.l5_st, (unsigned long long)s.l5_fix, (unsigned long long)s.l5_odd, (unsigned long long)s.l5_anc, (unsigned long long)s.l5_lost, (unsigned long long)s.l5_bc, (unsigned long long)s.l5_retro, s.l5_res);
    if (s.c7_bc || s.c7_anc) printf("level-7 counters: segment starts placed %llu, count put right %llu, no candidate %llu, line anchored %llu, dropped %llu; last first read %.2f cycles after its counter\n",
                        (unsigned long long)s.c7_bc, (unsigned long long)s.c7_fix, (unsigned long long)s.c7_fb, (unsigned long long)s.c7_anc, (unsigned long long)s.c7_lost, s.c7_res);
    if (s.dpb) printf("B units placed by the Viterbi after the stamp %llu, states relaxed %.1f a unit, start moved %llu, phase put right %llu\n", (unsigned long long)s.dpb, (double)s.dpb_st / (double)s.dpb, (unsigned long long)s.dpb_tr, (unsigned long long)s.dpb_re);
    if (s.dpba) printf("  of them in AUTO (up to the probe window) %llu\n", (unsigned long long)s.dpba);
    printf("busy windows (frame stamps) %llu, long spacings searched in them %llu\n", (unsigned long long)s.bwins, (unsigned long long)s.bwin);
    { const double ns = (double)(s.coast + s.search[0] + s.search[1] + s.search[2] + s.search[3]); printf("long spacings: without a search %.1f %%, searched: several hypotheses %.1f %%, noise / start %.1f %%, usual spacing did not fit %.1f %%, 28 group possible %.1f %%\n",
      100.0 * (double)s.coast / ns, 100.0 * (double)s.search[0] / ns, 100.0 * (double)s.search[1] / ns, 100.0 * (double)s.search[2] / ns, 100.0 * (double)s.search[3] / ns); }
    return 0;
}
