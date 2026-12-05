// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// rxbench: the weak-signal benchmark's single run (tools/rxbench.py runs the matrix and prints the table).
// A clean raw stream recording (rxfile's AAR3 records) is replayed through ardsp twice: once as it is, the reference,
// and once with complex white Gaussian noise added to the radio's I/Q samples, at a set carrier-to-noise ratio. The
// noisy decode is scored against the reference: lines kept, fields locked, lock losses and time to relock, luma PSNR,
// OSD glyph errors.
//   rxbench ref REC.bin OUT.ref [dev]                  decode clean (after the deviation scaling) and keep it
//   rxbench run REC.bin REF.ref cn seed [dev]          decode with noise, compare, print one line of key=value; the noise
//                                                      from 100 ms after the reference's first lock on (warm)
//   rxbench cold REC.bin REF.ref cn seed [dev]         the same with the noise from the start (time to the first lock)
//   rxbench dev REC.bin OUT.bin dev                    write the deviation-scaled recording (for rxfile)
//   rxbench noise REC.bin OUT.bin cn seed              write the recording with the noise of a run (from the start)
//   rxbench shift REC.bin OUT.bin frame mhz            write the recording with its frequency moved by mhz (in the
//                                                      demodulator's terms, vt = LO - f: + = the levels go up) from the
//                                                      first sweep hole at or after that stream frame on: an LO move
//                                                      as the radio takes it (the narrow filter's switch: 2 MHz; the
//                                                      AFC's steps), for rxfile RX_SWITCH. Prints the frame of that
//                                                      hole and of the one before (where the receiver would ask).
// cn: carrier / added noise power per sample in dB (999: none). seed: noise seed. dev: FM deviation scale (1: as
// recorded; 0.63 turns the owner's 1.9 MHz / 40 IRE VTX into a BetaFPV-like 1.19).
//
// The noise (realistic, nothing synthetic is added to the picture):
// - complex AWGN on every receiver-on I/Q read, before the 8-bit rounding and clipping; C/N = mean |z|^2 of the
//   receiver-on reads (DC removed) / the added noise power. One read is one sample of the radio's 22.4 MS/s stream
//   behind its +-9.86 MHz channel filter, so this is the C/N in that 19.7 MHz channel. Reads are 2 - 3 native samples
//   apart, where that filter's noise is correlated by only ~0.1, so the noise is drawn independently per read. FM
//   clicks come out of the engine's own discriminator as they would on the air.
// - the box's gain loop holds the total amplitude, so carrier plus noise is scaled back to the clean power
//   (carrier x 1/sqrt(1 + N/C)): the carrier sinks into the 8-bit range as it would.
// - frozen reads (the tap repeating its last value while the receiver re-arms) repeat the last NOISY value; reads
//   of the receiver's off time (|z| < 8) are left alone, as the noise enters ahead of the receiver.
// Deviation scaling: every step's frequency is found as the demodulator finds it: the native samples between two reads
// from the engine's own read times (ardsp_v3_plan) and c, the native-sample phase, fitted per freeze-free stretch (the
// k = 2 steps' frequencies, unique modulo 11.2 MHz, leave the signal's gap empty only with the right c); the alias inside
// the signal's window (inside the channel filter), the smoothest path where a k = 3 step has two (Viterbi). Then the
// phase is rebuilt with f' = f0 + dev (f - f0) around the recording's mean frequency f0, the amplitude kept. Checked:
// x0.63 of the owner's recordings decodes to 40 IRE = 1.18 .. 1.21 MHz (1.19 expected) and to the same picture (luma
// PSNR 35 - 43 dB against the original's decode, every line in place, no OSD glyph wrong). The sync tip comes to lie
// 0.6 - 0.85 MHz on the other side of the LO, where a VTX of that deviation on the same channel puts it; the radio's LO
// notch is not applied again (the amplitude's dips stay where the original crossed the LO).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ardsp.h"

typedef struct { uint32_t h[8]; uint16_t *ln; } frm_t;
static frm_t *fr; static int nfr;

static void load(const char *path) {
    FILE *in = fopen(path, "rb"); if (!in) { perror(path); exit(1); }
    int cap = 0; uint32_t h[8];
    while (fread(h, 4, 8, in) == 8) {
        const uint32_t nl = h[2];
        if (h[0] != 0x33524141u || nl > 253) break;
        uint16_t *ln = malloc((size_t)nl * 32);
        if (fread(ln, 32, nl, in) != nl) { free(ln); break; }
        if (nfr == cap) { cap = cap ? 2 * cap : 1024; fr = realloc(fr, (size_t)cap * sizeof *fr); }
        memcpy(fr[nfr].h, h, sizeof h); fr[nfr].ln = ln; nfr++;
    }
    fclose(in);
    if (!nfr) { fprintf(stderr, "%s: no AAR3 records\n", path); exit(1); }
}
static void tb_from(ardsp_tb3_t *tb, const uint32_t *h) {
    tb->mode = (int)(h[6] & 0xff); tb->ant = (int)(h[6] >> 16) & 1; tb->perline = (int)(h[6] >> 17) & 1;
    tb->plmask = (h[6] >> 18) & 1 ? (int)(0x100 | h[6] >> 24) : 0;
}
static inline int iq_i(uint16_t x) { return (int8_t)(x & 0xff); }
static inline int iq_q(uint16_t x) { return (int8_t)(x >> 8); }
static inline uint16_t mk_iq(double fi, double fq) {
    int ni = (int)lrint(fi), nq = (int)lrint(fq);
    ni = ni > 127 ? 127 : ni < -127 ? -127 : ni; nq = nq > 127 ? 127 : nq < -127 ? -127 : nq;
    return (uint16_t)((uint8_t)(int8_t)ni | ((uint16_t)(uint8_t)(int8_t)nq << 8));
}

// ---------------------------------------------------------------- noise
static uint64_t rng_s = 1;
static inline double urand(void) {                                 // xorshift64*
    rng_s ^= rng_s >> 12; rng_s ^= rng_s << 25; rng_s ^= rng_s >> 27;
    return (double)((rng_s * 2685821657736338717ull) >> 11) * (1.0 / 9007199254740992.0);
}
static inline double grand(void) {
    static int have; static double nx;
    if (have) { have = 0; return nx; }
    double u1, u2; do u1 = urand(); while (u1 <= 1e-300); u2 = urand();
    const double r = sqrt(-2 * log(u1)); have = 1; nx = r * sin(2 * M_PI * u2); return r * cos(2 * M_PI * u2);
}

// per-chain DC of the receiver-on reads (chain of a stream line: per-line recordings switch in the line pauses)
static double dc_i[2], dc_q[2];
static uint8_t *line_chain(int f) {                                // chain of each stream line of frame f
    static uint8_t chl[256]; ardsp_tb3_t tb; memset(&tb, 0, sizeof tb); tb_from(&tb, fr[f].h);
    const int nl = (int)fr[f].h[2]; const uint16_t *ln = fr[f].ln;
    if (!tb.perline) { memset(chl, (uint8_t)(tb.ant & 1), sizeof chl); return chl; }
    if (tb.plmask & 0x100) {                                       // as ardsp_v3_plan(): the chain after each line pause
        int k = 0;
        for (int L = 0; L < nl; L++) {
            if ((uint16_t)((L + 1 < nl ? ln[16 * (L + 1)] : (uint16_t)fr[f].h[3]) - ln[16 * L]) > 1000) k++;
            chl[L] = (uint8_t)(k == 0 ? tb.ant & 1 : k <= 8 ? (tb.plmask >> (k - 1)) & 1 : (tb.plmask >> 7) & 1);
        }
    } else for (int L = 0; L < nl; L++) chl[L] = (uint8_t)(ln[16 * L] & 1);
    return chl;
}
static double carrier_power(void) {
    double si[2] = {0, 0}, sq[2] = {0, 0}, s2 = 0; uint64_t n[2] = {0, 0};
    for (int f = 0; f < nfr; f++) {
        const uint8_t *chl = line_chain(f);
        for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) {
            const uint16_t x = fr[f].ln[16 * L + j]; const int I = iq_i(x), Q = iq_q(x);
            if (I * I + Q * Q >= 64) { si[chl[L]] += I; sq[chl[L]] += Q; n[chl[L]]++; }
        }
    }
    for (int c = 0; c < 2; c++) { dc_i[c] = n[c] ? si[c] / n[c] : 0; dc_q[c] = n[c] ? sq[c] / n[c] : 0; }
    uint64_t nn = 0;
    for (int f = 0; f < nfr; f++) {
        const uint8_t *chl = line_chain(f);
        for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) {
            const uint16_t x = fr[f].ln[16 * L + j]; const int I = iq_i(x), Q = iq_q(x);
            if (I * I + Q * Q >= 64) { const double a = I - dc_i[chl[L]], b = Q - dc_q[chl[L]]; s2 += a * a + b * b; nn++; }
        }
    }
    return nn ? s2 / nn : 1;
}
static void add_noise(double cn, int from) {                       // (frames from `from` on)
    const double pc = carrier_power(), pn = pc / pow(10, cn / 10), sig = sqrt(pn / 2), agc = sqrt(pc / (pc + pn));
    for (int f = from; f < nfr; f++) {
        const uint8_t *chl = line_chain(f);
        uint16_t prev_in = fr[f].ln[1], prev_out = prev_in;
        for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) {
            uint16_t *p = &fr[f].ln[16 * L + j]; const uint16_t x = *p;
            const int frozen = (L || j > 1) && x == prev_in; prev_in = x;
            const int I = iq_i(x), Q = iq_q(x);
            if (frozen) { *p = prev_out; continue; }
            if (I * I + Q * Q < 64) { prev_out = x; continue; }
            const int c = chl[L];
            uint16_t y = mk_iq(dc_i[c] + agc * (I - dc_i[c] + sig * grand()), dc_q[c] + agc * (Q - dc_q[c] + sig * grand()));
            if (y == prev_out) y ^= 0x0001;                         // (never fake a frozen tap)
            *p = y; prev_out = y;
        }
    }
}

// ---------------------------------------------------------------- deviation scaling
// Read times from the engine's own plan (stamps rounded to the bus clock, the read period, the odd-line correction).
#define FS 22.4
typedef struct { int64_t t; uint16_t x; uint8_t chain, use, brk; } rd_t;   // brk: a new run starts here (pause, hole, freeze, chain)
static rd_t *rd; static size_t nrd; static uint8_t *fr_ok; static size_t *fr_rd0;   // (fr_rd0: a frame's first read)
static uint8_t *am, *sq, *srr; static float *angs;                 // per read: 7 t mod 125; per step: 7 dt = 125 sq + srr, its angle
static void read_times(void) {
    ardsp_t *d = ardsp_new(8.4e6, NULL, NULL, NULL);
    ardsp_tb3_t tb; memset(&tb, 0, sizeof tb);
    static ardsp_v3plan_t pl;
    size_t cap = 0; nrd = 0; fr_ok = calloc((size_t)nfr, 1); fr_rd0 = calloc((size_t)nfr + 1, sizeof *fr_rd0);
    for (int f = 0; f < nfr; f++) {
        const int nl = (int)fr[f].h[2]; tb_from(&tb, fr[f].h); fr_rd0[f] = nrd;
        if (!ardsp_v3_plan(d, &tb, fr[f].ln, nl, fr[f].h[3], &pl, 16384)) continue;
        fr_ok[f] = 1;
        const uint8_t *chl = line_chain(f);
        if (nrd + (size_t)nl * 15 > cap) { cap = cap ? 2 * cap + (size_t)nl * 15 : 1 << 20; rd = realloc(rd, cap * sizeof *rd); }
        for (int L = 0; L < nl; L++) for (int j = 1; j < 16; j++) {
            rd_t *r = &rd[nrd++];
            r->t = pl.nxt[L] - (int64_t)(15 - j) * pl.rc; r->x = fr[f].ln[16 * L + j]; r->chain = chl[L];
        }
    }
    ardsp_free(d); fr_rd0[nfr] = nrd;
    // runs: a read starts a new run after a gap (line pause), at a chain change, or after an unusable read
    for (size_t i = 0; i < nrd; i++) {
        const int I = iq_i(rd[i].x), Q = iq_q(rd[i].x);
        const int frozen = i && rd[i].x == rd[i - 1].x;
        rd[i].use = !frozen && I * I + Q * Q >= 64;
        rd[i].brk = !i || !rd[i - 1].use || !rd[i].use || rd[i].chain != rd[i - 1].chain || rd[i].t - rd[i - 1].t > 120 || rd[i].t <= rd[i - 1].t;
    }
    am = malloc(nrd); sq = calloc(nrd, 1); srr = calloc(nrd, 1); angs = calloc(nrd, sizeof *angs);
    for (size_t i = 0; i < nrd; i++) {
        am[i] = (uint8_t)((7 * rd[i].t) % 125);
        if (rd[i].brk) continue;
        const int64_t dd = 7 * (rd[i].t - rd[i - 1].t);
        sq[i] = (uint8_t)(dd / 125); srr[i] = (uint8_t)(dd % 125);
        const rd_t *a = &rd[i - 1], *b = &rd[i];
        const double ai = iq_i(a->x) - dc_i[a->chain], aq = iq_q(a->x) - dc_q[a->chain], bi = iq_i(b->x) - dc_i[b->chain], bq = iq_q(b->x) - dc_q[b->chain];
        angs[i] = (float)atan2(bq * ai - bi * aq, bi * ai + bq * aq);   // arg(b conj(a)), DC removed
    }
}
// native samples between reads i-1 and i: floor((7 t_i + c) / 125) - floor((7 t_(i-1) + c) / 125)
static inline int kstep(size_t i, int c) { return sq[i] + ((am[i - 1] + c) % 125 + srr[i] >= 125); }
static int fit_c(size_t a, size_t b, const int *gapbin) {          // native-sample phase of the reads a .. b-1 (a stretch without freezes)
    // score: k = 2 steps whose frequency (unique modulo 11.2 MHz) lands in the signal's gap. Without a gap yet
    // (gapbin NULL): the emptiest 1.6 MHz of the 11.2 MHz circle.
    int best = 0, bs = 1 << 30;
    static int sc[125];
    for (int c = 0; c < 125; c++) {
        int h[112]; memset(h, 0, sizeof h); int n2 = 0;
        if (b > a + 40000) b = a + 40000;                           // (plenty to fit one constant)
        for (size_t i = a + 1; i < b; i++) {
            if (rd[i].brk || kstep(i, c) != 2) continue;
            double u = angs[i] * FS / (2 * M_PI * 2); u = fmod(u + 11.2, 11.2);
            int bi = (int)(u / 0.1); if (bi > 111) bi = 111;
            h[bi]++; n2++;
        }
        int s;
        if (gapbin) { s = 0; for (int q = 0; q < 112; q++) if (gapbin[q]) s += h[q]; }
        else { s = 1 << 30; for (int q = 0; q < 112; q++) { int w = 0; for (int r = 0; r < 16; r++) w += h[(q + r) % 112]; if (w < s) s = w; } }
        sc[c] = s; if (s < bs) { bs = s; best = c; }
    }
    // the middle of the best plateau (c that give the same k for every step score the same)
    int lo = best, hi = best;
    while (sc[(lo + 124) % 125] == bs && hi - lo < 124) lo--;
    while (sc[(hi + 1) % 125] == bs && hi - lo < 124) hi++;
    return (((lo + hi) / 2) % 125 + 125) % 125;
}
static int syn_keep; static double *syn_fq, syn_f0; static int *syn_kq;   // (syn: the steps of scale_dev)
static size_t sh_from = (size_t)-1; static double sh_mhz;          // (shift: from this read on, by sh_mhz)
static void scale_dev(double dev) {
    carrier_power(); read_times();
    // stretches between freezes / holes (c is constant inside one)
    size_t *sa = NULL; int ns = 0, cs = 0;
    for (size_t i = 0; i <= nrd; i++) {
        const int cut = i == nrd || (i && (rd[i].x == rd[i - 1].x || iq_i(rd[i].x) * iq_i(rd[i].x) + iq_q(rd[i].x) * iq_q(rd[i].x) < 64));
        if (i == 0 || cut) { if (ns == cs) { cs = cs ? 2 * cs : 256; sa = realloc(sa, (size_t)cs * sizeof *sa); } sa[ns++] = i; }
    }
    int *cc = calloc((size_t)ns, sizeof *cc);
    // first: c per long stretch from the emptiest arc; the gap from all of them; then c again against that gap
    int hist[112] = {0}; int gap[112] = {0};
    for (int s = 0; s + 1 < ns; s++) {
        if (sa[s + 1] - sa[s] < 600) { cc[s] = -1; continue; }
        cc[s] = fit_c(sa[s], sa[s + 1], NULL);
        for (size_t i = sa[s] + 1; i < sa[s + 1]; i++) {
            if (rd[i].brk || kstep(i, cc[s]) != 2) continue;
            double u = fmod(angs[i] * FS / (4 * M_PI) + 11.2, 11.2); int bi = (int)(u / 0.1); if (bi > 111) bi = 111; hist[bi]++;
        }
    }
    int tot = 0, mx = 0; for (int q = 0; q < 112; q++) { tot += hist[q]; if (hist[q] > mx) mx = hist[q]; }
    // the gap: bins below 0.1 % of the peak, the longest circular run of them
    int bq = 0, bl = 0;
    for (int q = 0; q < 112; q++) { int l = 0; while (l < 112 && hist[(q + l) % 112] * 1000 <= mx) l++; if (l > bl) { bl = l; bq = q; } }
    for (int r = 0; r < bl; r++) gap[(bq + r) % 112] = 1;
    const double gc = fmod((bq + bl / 2.0) * 0.1, 11.2);              // gap centre: the window is (gc, gc + 11.2)
    for (int s = 0; s + 1 < ns; s++) if (sa[s + 1] - sa[s] >= 600) cc[s] = fit_c(sa[s], sa[s + 1], gap);
    if (getenv("RXB_DEBUG")) {
        int ch[125] = {0}; long nlong = 0, rlong = 0;
        for (int s = 0; s + 1 < ns; s++) if (cc[s] >= 0) { ch[cc[s]]++; nlong++; rlong += (long)(sa[s + 1] - sa[s]); }
        fprintf(stderr, "c of %ld long stretches (%ld reads of %zu):", nlong, rlong, nrd);
        for (int c = 0; c < 125; c++) if (ch[c]) fprintf(stderr, " %d:%d", c, ch[c]);
        fprintf(stderr, "\n");
    }
    // window from the k = 2 frequencies, unwrapped from the gap centre
    double wlo = gc + 11.2, whi = gc;
    {
        int h2[1120] = {0};
        for (int s = 0; s + 1 < ns; s++) if (cc[s] >= 0) for (size_t i = sa[s] + 1; i < sa[s + 1]; i++) {
            if (rd[i].brk || kstep(i, cc[s]) != 2) continue;
            double u = angs[i] * FS / (4 * M_PI); u = gc + fmod(u - gc + 22.4, 11.2);
            int bi = (int)((u - gc) / 0.01); if (bi < 0) bi = 0; if (bi > 1119) bi = 1119; h2[bi]++;
        }
        int n = 0; for (int q = 0; q < 1120; q++) n += h2[q];
        int acc = 0; for (int q = 0; q < 1120; q++) { acc += h2[q]; if (acc >= n / 1000 + 1) { wlo = gc + q * 0.01; break; } }
        acc = 0; for (int q = 1119; q >= 0; q--) { acc += h2[q]; if (acc >= n / 1000 + 1) { whi = gc + q * 0.01; break; } }
        wlo -= 0.2; whi += 0.2;
        // The k = 2 steps tell the frequency only modulo 11.2 MHz, the others do not have that period (k = 3: 7.47):
        // the true window is the one inside the radio's channel filter, centred within +-5.6 MHz of the LO.
        while (0.5 * (wlo + whi) > 5.6) { wlo -= 11.2; whi -= 11.2; }
        while (0.5 * (wlo + whi) < -5.6) { wlo += 11.2; whi += 11.2; }
    }
    // resolve every step: the aliases inside the window are the candidates (k = 2: one; k = 3: one or two), and per
    // run of steps the smoothest path through them is taken (Viterbi, cost |f - f_before|); f0 = the mean frequency
    double *fq = calloc(nrd, sizeof *fq); int *kq = calloc(nrd, sizeof *kq);
    double fsum = 0, ksum = 0; long namb = 0, nout = 0, nst = 0;
    size_t rcap = 0; double (*cf)[4] = NULL, (*cost)[4] = NULL; uint8_t (*from)[4] = NULL, *ncand = NULL; size_t *idx = NULL;
    for (int s = 0; s + 1 < ns; s++) {
        int c = cc[s]; if (c < 0) { for (int t = s; t >= 0; t--) if (cc[t] >= 0) { c = cc[t]; break; } if (c < 0) c = 0; }
        size_t i = sa[s] + 1;
        while (i < sa[s + 1]) {
            if (rd[i].brk) { i++; continue; }
            size_t n = 0;                                          // one run: steps i .. while no break
            for (size_t j = i; j < sa[s + 1] && !rd[j].brk; j++) {
                const int k = kstep(j, c); if (k < 1) break;
                if (n == rcap) { rcap = rcap ? 2 * rcap : 4096; cf = realloc(cf, rcap * sizeof *cf); cost = realloc(cost, rcap * sizeof *cost); from = realloc(from, rcap * sizeof *from); ncand = realloc(ncand, rcap); idx = realloc(idx, rcap * sizeof *idx); }
                const double P = FS / k, u = angs[j] * FS / (2 * M_PI * k);
                int nc = 0; double near = 0, nd = 1e9;
                for (int m = -7; m <= 7; m++) {
                    const double f = u + m * P, out = f < wlo ? wlo - f : f > whi ? f - whi : 0;
                    if (!out && nc < 4) cf[n][nc++] = f;
                    if (out < nd) { nd = out; near = f; }
                }
                if (!nc) { cf[n][0] = near; nc = 1; nout++; }
                namb += nc > 1; nst++; ncand[n] = (uint8_t)nc; idx[n] = j; kq[j] = k; n++;
            }
            if (!n) { i++; continue; }
            for (int q = 0; q < ncand[0]; q++) cost[0][q] = 0;
            for (size_t t = 1; t < n; t++) for (int q = 0; q < ncand[t]; q++) {
                double bc = 1e18; int bf = 0;
                for (int r = 0; r < ncand[t - 1]; r++) { const double v = cost[t - 1][r] + fabs(cf[t][q] - cf[t - 1][r]); if (v < bc) { bc = v; bf = r; } }
                cost[t][q] = bc; from[t][q] = (uint8_t)bf;
            }
            int q = 0; for (int r = 1; r < ncand[n - 1]; r++) if (cost[n - 1][r] < cost[n - 1][q]) q = r;
            for (size_t t = n; t-- > 0; ) { const size_t j = idx[t]; fq[j] = cf[t][q]; fsum += fq[j] * kq[j]; ksum += kq[j]; if (t) q = from[t][q]; }
            i = idx[n - 1] + 1;
        }
    }
    free(cf); free(cost); free(from); free(ncand); free(idx);
    const double f0 = ksum ? fsum / ksum : 0;
    if (syn_keep) {                                                // (syn: keep the steps' frequencies, rebuild nothing)
        syn_fq = fq; syn_kq = kq; syn_f0 = f0;
        fprintf(stderr, "rxbench syn: window %.2f .. %.2f MHz, f0 %.2f, steps %ld\n", wlo, whi, f0, nst);
        free(cc); free(sa); free(am); free(sq); free(srr); free(angs); return;
    }
    // rebuild: phase of each run starts at the original's; frozen reads repeat the last output; off reads stay
    uint16_t *out = malloc(nrd * sizeof *out); double ph = 0;
    for (size_t i = 0; i < nrd; i++) {
        const rd_t *r = &rd[i]; const int I = iq_i(r->x), Q = iq_q(r->x);
        if (i && r->x == rd[i - 1].x) { out[i] = out[i - 1]; continue; }
        if (I * I + Q * Q < 64) { out[i] = r->x; continue; }
        const double a = I - dc_i[r->chain], b = Q - dc_q[r->chain], amp = sqrt(a * a + b * b);
        if (r->brk || !kq[i]) ph = atan2(b, a);
        else ph += 2 * M_PI * (f0 + dev * (fq[i] - f0) + (i >= sh_from ? sh_mhz : 0)) * kq[i] / FS;   // (the I/Q rotate the other way: vt = LO - f)
        uint16_t y = mk_iq(dc_i[r->chain] + amp * cos(ph), dc_q[r->chain] + amp * sin(ph));
        if (i && y == out[i - 1]) y ^= 0x0001;
        out[i] = y;
    }
    size_t k = 0;
    for (int f = 0; f < nfr; f++) {                               // (frames the plan refused keep their reads)
        if (!fr_ok[f]) continue;
        for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) if (k < nrd) fr[f].ln[16 * L + j] = out[k++];
    }
    fprintf(stderr, "rxbench dev %.3f: %d stretches, gap %.1f MHz wide, window %.2f .. %.2f MHz, f0 %.2f, steps %ld (two in window %.2f %%, none %.3f %%)\n",
            dev, ns, bl * 0.1, wlo, whi, f0, nst, nst ? 100.0 * namb / nst : 0, nst ? 100.0 * nout / nst : 0);
    free(out); free(fq); free(kq); free(cc); free(sa); free(am); free(sq); free(srr); free(angs);
}

// ---------------------------------------------------------------- synthetic sample paths (syn)
// The same picture through each of the radio's sample paths, with the noise where it enters on the air: ahead of the
// channel filter. From a clean recording, scale_dev's per-step frequencies give the transmitted frequency track
// (linear between the steps' centres, across the line pauses too: the track is the truth, whatever reads it). It is
// made into the radio's native stream: 22.4 MS/s FM of constant amplitude, complex white Gaussian noise added, the
// channel filter (a 41-tap windowed sinc, -6 dB at +-8.7 MHz: code 4, "wide"; +-5.1 MHz: code 3, "narrow", whose tap
// holds each value for 35.85 cycles: 11.16 MS/s), the receiver's off times (the recording's sweep holes) zero, the gain
// loop's scaling to the recording's power, 8-bit rounding. Then it is read
//   cpu: at the recording's own read times (46 or 48.5 cycles, line pauses; its frozen reads repeat) -> AAR3 records
//   dma: by the radio's DMA (AAD1 frames of 4032 reads in AADR records, as aadmarec writes them): every RXB_DMA_T
//        cycles (24.766), on a bounded random walk (RXB_DMA_WALK cycles per read, 0.4) with a delay at every 1024-read
//        block (RXB_DMA_HIC cycles, 5): the timing measured on the box (sessions/2026-12-04/dmaengine/NOTES.md)
// C/N: carrier / noise power in the wide filter's noise bandwidth (the same noise density for both filters: the
// narrow one passes 2.3 dB less of it). The narrow filter's runs move the track 2 MHz up as the receiver's narrow
// mode moves its LO (the signal in the filter's middle); decode those with ARDSP_NARROW=1. The track carries what the
// recording's 8.7 MS/s reads saw (video to ~4.3 MHz): the comparison is of noise and timing, not of resolution.
static float *nat_i, *nat_q; static int64_t nat_n0; static size_t nat_len;   // filtered native stream (22.4 MS/s grid)
static int64_t (*holes)[2]; static int nholes;
static int in_hole(double t) {
    int lo = 0, hi = nholes;
    while (lo < hi) { const int m = (lo + hi) / 2; if (holes[m][1] < t) lo = m + 1; else hi = m; }
    return lo < nholes && holes[lo][0] <= t && t <= holes[lo][1];
}
static void lp_design(double fc, double *h, int L) {                // windowed sinc (Blackman), -6 dB at fc (MHz), DC gain 1
    double s = 0;
    for (int k = -L; k <= L; k++) {
        const double x = 2 * fc / FS * k, sn = k ? sin(M_PI * x) / (M_PI * x) : 1, w = 0.42 + 0.5 * cos(M_PI * k / (L + 1)) + 0.08 * cos(2 * M_PI * k / (L + 1));
        h[k + L] = 2 * fc / FS * sn * w; s += h[k + L];
    }
    for (int k = 0; k <= 2 * L; k++) h[k] /= s;
}
static const double *trk_tc, *trk_tf; static size_t trk_n; static double trk_lp;
static double *trk_e; static size_t trk_ne;                       // sync leading edges of the track (times)
// a gap no earlier line fills: the CPU path's pauses are at the same place on every line (2.25 .. 5.25 us after the
// sync's leading edge on chain A, 2.75 .. 6.55 PER LINE): over the sync tip's end and the back porch. A sync's trailing
// edge in the gap (4.7 us after the leading one) is put there: the tip's level until then, the porch's after it;
// any other gap: the straight line across
static double trk_gap(size_t p, double u) {
    const double a = trk_tc[p], b = trk_tc[p + 1];
    size_t lo = 0, hi = trk_ne;
    while (lo < hi) { const size_t m = (lo + hi) / 2; if (trk_e[m] <= a) lo = m + 1; else hi = m; }
    if (lo > 0) {
        const double te = trk_e[lo - 1] + 1880.0;                  // (4.7 us)
        if (te > a && te < b) { const double x = (u - te) / 60.0 + 0.5; const double w = x < 0 ? 0 : x > 1 ? 1 : x; return trk_tf[p] + w * (trk_tf[p + 1] - trk_tf[p]); }
    }
    return trk_tf[p] + (trk_tf[p + 1] - trk_tf[p]) * (u - a) / (b - a);
}
// the track at time t: between two step centres that are at most 150 cycles apart (no pause between them), else from up
// to `back` lines earlier (NAN when none of them was read; back 4: the straight line across as the last resort)
static double trk_at(double t, int back) {
    for (int b = 0; b <= (back > 3 ? 3 : back); b++) {
        const double u = t - b * trk_lp;
        size_t lo = 0, hi = trk_n;
        while (lo < hi) { const size_t m = (lo + hi) / 2; if (trk_tc[m] <= u) lo = m + 1; else hi = m; }
        if (lo == 0 || lo >= trk_n) continue;
        const size_t p = lo - 1;
        if (trk_tc[p + 1] - trk_tc[p] <= 150) return trk_tf[p] + (trk_tf[p + 1] - trk_tf[p]) * (u - trk_tc[p]) / (trk_tc[p + 1] - trk_tc[p]);
        if (back > 3) return trk_gap(p, u);
    }
    if (back > 3) return t <= trk_tc[0] ? trk_tf[0] : trk_tf[trk_n - 1];
    return NAN;
}
// RXB_PAT=ntsc|pal: instead of the recording's picture, a test pattern made here (the recording still gives the CPU
// path's read times): a composite signal by the standard (NTSC 525 / 59.94, setup 7.5 IRE; PAL 625 / 50), sync and
// the vertical interval's pulses, burst, and on the active lines from the top: 75 % colour bars, a multiburst (packets
// of 0.5, 1, 2, 3, 4.2, 5 MHz, +-20 IRE around 50), eight black / white bars with sharp edges (rise 100 ns), a flat grey.
// RXB_PAT=ntsc2 (the line comb's tests): diagonal black / white bars (45 deg, steep), 3 MHz gratings turned 90 / 180 deg a
// field line, colour blocks on grey of the same luma (red, blue; magenta stripes two field lines high), luma packets at
// 2.5, 3.0, 3.58, 4.0, 4.5 MHz.
// FM: sync tip at RXB_PAT_TIP MHz (0.65, the standard wide LO), 1.9 MHz per 40 IRE (RXB_PAT_DEV), lower frequency
// for white (vt = LO - f, as the demodulator has it). The receiver's off times are left out.
static int pat_mode;                                              // 0 off, 1 NTSC, 2 PAL
static double pat_tip = 0.65, pat_dev = 1.9;
static inline double pat_edge(double x, double rise) {           // 0 .. 1 over a raised cosine of width rise, centred on 0
    if (x <= -0.5 * rise) return 0;
    if (x >= 0.5 * rise) return 1;
    return 0.5 - 0.5 * cos(M_PI * (x / rise + 0.5));
}
static inline double pat_box(double x, double a, double b, double rise) { return pat_edge(x - a, rise) - pat_edge(x - b, rise); }
static double pat_at(double tc) {                                  // tc: radio cycles (400 MHz)
    const int pal = pat_mode == 2;
    const double us = tc / 400.0, H = pal ? 64.0 : 1e3 / 15.734264, fsc = pal ? 4.43361875 : 3.579545454;
    const int NH = pal ? 1250 : 1050;
    const double tau = fmod(us, NH * H / 2), hh = H / 2;
    const int hl = (int)(tau / hh); const double x = tau - hl * hh;   // half-line, time into it
    double lev;                                                       // in units: sync tip -40, blanking 0, NTSC white 100 (PAL 700 mV = 93.3)
    const double rs = 0.14;                                           // (sync edges: 140 ns)
    int eq, br;
    if (!pal) { eq = (hl < 6) || (hl >= 12 && hl < 18) || (hl >= 525 && hl < 531) || (hl >= 537 && hl < 543); br = (hl >= 6 && hl < 12) || (hl >= 531 && hl < 537); }
    else { eq = (hl >= 1245) || (hl >= 5 && hl < 10) || (hl >= 620 && hl < 625) || (hl >= 630 && hl < 635); br = (hl < 5) || (hl >= 625 && hl < 630); }
    const double sw = pal ? 4.7 : 4.7, ew = pal ? 2.35 : 2.3, bw = hh - (pal ? 4.7 : 4.7);
    if (eq) return pat_tip - (1 - pat_box(x, 0.5, 0.5 + ew, rs)) * pat_dev;
    if (br) return pat_tip - (1 - pat_box(x, 0.5, 0.5 + bw, rs)) * pat_dev;
    // a line (starts at an even half-line) or its second half
    const double lt = (hl & 1) ? x + hh : x;                          // time from the line's start (its sync leading edge at 0.5 us)
    const int line = (hl - (hl & 1)) / 2;                             // line of the frame, 0-based
    const double ts = lt - 0.5;                                       // from the sync's leading edge
    lev = -40.0 * pat_box(ts, 0, sw, rs);
    // burst
    const double b0 = pal ? 5.6 : 5.3, bn = pal ? 10 : 9, bl = bn / fsc;
    const double env = pat_box(ts, b0, b0 + bl, 0.3);
    const double wt = 2 * M_PI * fsc * us;
    const int vsw = pal ? ((line & 1) ? -1 : 1) : 1;                  // (PAL: V switch)
    double ch = 0;
    if (env > 0) ch += env * 20.0 * (pal ? -sin(wt) * cos(M_PI / 4) + vsw * cos(wt) * sin(M_PI / 4) : -sin(wt));
    // active lines
    const int fl = pal ? (line < 312 ? line : line - 312) : (line < 262 ? line : line - 262);   // (line in its field, roughly)
    const int a0 = pal ? 23 : 21, a1 = pal ? 309 : 261;
    const double x0 = pal ? 10.5 : 10.9, x1 = pal ? 62.5 : 62.0;
    if (fl >= a0 && fl < a1) {
        const double y = (double)(fl - a0) / (a1 - a0), aw = pat_box(ts, x0, x1, 0.2);
        const double setup = pal ? 0 : 7.5, wh = pal ? 93.33 : 100.0, k_ = wh - setup;
        double Y = 0, U = 0, V = 0, l = 0;
        if (pat_mode == 3) {                                          // RXB_PAT=ntsc2: the comb's tests (rxbench.c, above)
            const double fl_ = (double)(fl - a0);
            if (y < 0.25) {                                           // diagonal black / white bars: 45 deg (left), steep (right)
                const double sl = ts < 36.0 ? 0.164 : 0.05, ph = fmod(ts - sl * fl_ + 1000.0, 4.0);
                l = 15 + 70 * (pat_box(ph, 1.0, 3.0, 0.1));
            } else if (y < 0.5) {                                     // 3 MHz gratings, +-20 IRE: turned 90 deg a field line (left), 180 (right)
                const double q = ts < 36.0 ? 0.25 : 0.5;
                l = 50 + 20 * sin(2 * M_PI * (3.0 * ts - q * fl_)) * pat_box(ts, x0 + 1.0, x1 - 1.0, 0.3);
            } else if (y < 0.75) {                                    // colour blocks on grey 50 IRE, the same luma (pure chroma, 20 IRE): red, blue; magenta stripes two field lines high
                const double yb = (y - 0.5) / 0.25; l = 50;
                const int inb = yb > 0.25 && yb < 0.75, st = ((fl - a0) >> 1) & 1;
                if (inb && ts > 20 && ts < 30) { U = -0.25; V = 0.6; }
                if (inb && ts > 35 && ts < 45) { U = 0.6; V = -0.15; }
                if (st && ts > 50 && ts < 58 && yb > 0.1 && yb < 0.9) { U = 0.45; V = 0.45; }
                ch += 20.0 / 0.65 * (U * sin(wt) + V * cos(wt)) * aw;
            } else {                                                  // luma packets, vertically the same: 2.5, 3.0, 3.58, 4.0, 4.5 MHz
                static const double mf[5] = {2.5, 3.0, 3.579545, 4.0, 4.5};
                const double pw = (x1 - x0 - 2.0) / 5; l = 50;
                for (int q = 0; q < 5; q++) { const double a = x0 + 1.0 + q * pw + 0.4, b = a + pw - 0.8; const double e = pat_box(ts, a, b, 0.3); if (e > 0) l += e * 20.0 * sin(2 * M_PI * mf[q] * (ts - a)); }
            }
        } else
        if (y < 0.33) {                                               // colour bars
            static const double bars[7][3] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0}, {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}};
            const double bwd = (x1 - x0) / 7; int k = (int)((ts - x0) / bwd); k = k < 0 ? 0 : k > 6 ? 6 : k;
            double R = 0, G = 0, B = 0;
            for (int q = 0; q < 7; q++) { const double w = pat_box(ts, x0 + q * bwd, x0 + (q + 1) * bwd, 0.15); R += w * bars[q][0]; G += w * bars[q][1]; B += w * bars[q][2]; }
            (void)k;
            Y = 0.299 * R + 0.587 * G + 0.114 * B; U = 0.492111 * (B - Y); V = 0.877283 * (R - Y);
            l = setup + k_ * Y; ch += k_ * (U * sin(wt) + vsw * V * cos(wt)) * aw;
        } else if (y < 0.55) {                                        // multiburst
            static const double mf[6] = {0.5, 1.0, 2.0, 3.0, 4.2, 5.0};
            const double pw = (x1 - x0 - 2.0) / 6; l = 50;
            for (int q = 0; q < 6; q++) { const double a = x0 + 1.0 + q * pw + 0.4, b = a + pw - 0.8; const double e = pat_box(ts, a, b, 0.3); if (e > 0) l += e * 20.0 * sin(2 * M_PI * mf[q] * (ts - a)); }
        } else if (y < 0.8) {                                         // black / white bars, sharp edges
            const double bwd = (x1 - x0) / 8; l = 15;
            for (int q = 1; q < 8; q += 2) l += 70.0 * pat_box(ts, x0 + q * bwd, x0 + (q + 1) * bwd, 0.1);
        } else l = 50;
        lev += aw * l;
    }
    lev += ch;
    return pat_tip - (lev + 40.0) * pat_dev / 40.0;
}
static int cmpf(const void *x, const void *y) { const float a = *(const float *)x, b = *(const float *)y; return a < b ? -1 : a > b; }
static double nat_gain;                                            // gain loop: to the recording's power
double nat_gain_(void) { return nat_gain; }
// (RXB_NARROW_TH: the narrow codes' hold in cycles, 35.85 by default; the radio's is 250/7 = 35.714 (dma_tl.c).
// RXB_HOLE_NOISE=a: in the receiver's off times the tap goes on with noise of about a LSB (held as the filter's
// samples are) instead of exact zeros, as the box's streams have it.)
static double nar_th(void) { static double v = -1; if (v < 0) v = getenv("RXB_NARROW_TH") ? atof(getenv("RXB_NARROW_TH")) : 35.85; return v; }
static double hole_na(void) { static double v = -1; if (v < 0) v = getenv("RXB_HOLE_NOISE") ? atof(getenv("RXB_HOLE_NOISE")) : 0; return v; }
static inline void hole_val(int64_t n, double g, float *I, float *Q) {   // (noise for native / hold n, in the stream's units before gain g)
    uint64_t z = (uint64_t)n * 0x9E3779B97F4A7C15ull; z ^= z >> 29; z *= 0xBF58476D1CE4E5B9ull; z ^= z >> 32;
    const double a = hole_na() * 1.7 / (g > 0 ? g : 1);
    *I = (float)(a * ((double)(z & 0xffff) / 32768.0 - 1.0)); *Q = (float)(a * ((double)((z >> 16) & 0xffff) / 32768.0 - 1.0));
}
static inline void nat_at(double t, int narrow, float *I, float *Q) {   // the tap's value at radio time t (cycles)
    if (in_hole(t)) { if (hole_na() > 0) { hole_val(narrow ? (int64_t)floor(t / nar_th()) : (int64_t)floor(t * 7.0 / 125.0), nat_gain_(), I, Q); } else *I = *Q = 0; return; }
    if (!narrow) {
        const int64_t n = (int64_t)floor(t * 7.0 / 125.0) - nat_n0;
        if (n < 0 || (size_t)n >= nat_len) { *I = *Q = 0; return; }
        *I = nat_i[n]; *Q = nat_q[n]; return;
    }
    const double Th = nar_th(), tl = floor(t / Th) * Th, x = tl * 7.0 / 125.0 - (double)nat_n0;   // (the hold's latch time)
    const int64_t n = (int64_t)floor(x); const float w = (float)(x - (double)n);
    if (n < 0 || (size_t)n + 1 >= nat_len) { *I = *Q = 0; return; }
    *I = nat_i[n] + w * (nat_i[n + 1] - nat_i[n]); *Q = nat_q[n] + w * (nat_q[n + 1] - nat_q[n]);
}
static uint16_t q8(float I, float Q) { return mk_iq(nat_gain * I, nat_gain * Q); }
// (audit: RXB_NARROW_AT="ms,ms,...": dma4 reads the narrow filter's native stream (code 3: held 35.85 cycles, the track
// 2 MHz up) between the switch times, each snapped to the start of the next receiver-off time (the sweep hole, where the
// radio takes a filter change); wide outside. The narrow stream is made first and kept here.)
static float *nn_i, *nn_q; static int64_t nn_n0; static size_t nn_len; static double nn_gain; static int nn_have;
static double nsw_t[64]; static int nsw_n;
static inline void nat_at_n(double t, float *I, float *Q) {
    if (in_hole(t)) { if (hole_na() > 0) hole_val((int64_t)floor(t / nar_th()), nn_gain, I, Q); else *I = *Q = 0; return; }
    const double Th = nar_th(), tl = floor(t / Th) * Th, x = tl * 7.0 / 125.0 - (double)nn_n0;
    const int64_t n = (int64_t)floor(x); const float w = (float)(x - (double)n);
    if (n < 0 || (size_t)n + 1 >= nn_len) { *I = *Q = 0; return; }
    *I = nn_i[n] + w * (nn_i[n + 1] - nn_i[n]); *Q = nn_q[n] + w * (nn_q[n + 1] - nn_q[n]);
}
// RXB_FADES=T_MS:DUR_MS:DEPTH_DB[,...]: the carrier fades by DEPTH sin^2 over DUR from T (ms into the recording); the
// noise stays (a fixed-gain receiver: C/N falls by the depth). For narrow AUTO tests on the DMA stream (syn dma4).
static double fade_gain(double t) {
    static int n = -1; static double fa[64][3];
    if (n < 0) { n = 0; for (const char *q = getenv("RXB_FADES"); q && *q && n < 64; ) { if (sscanf(q, "%lf:%lf:%lf", &fa[n][0], &fa[n][1], &fa[n][2]) == 3) n++; q = strchr(q, ','); if (q) q++; } }
    double db = 0; const double ms = (t - (double)rd[0].t) / 400e3;
    for (int k = 0; k < n; k++) if (ms >= fa[k][0] && ms < fa[k][0] + fa[k][1]) { const double x = sin(M_PI * (ms - fa[k][0]) / fa[k][1]); db += fa[k][2] * x * x; }
    return db > 0 ? pow(10.0, -db / 20.0) : 1.0;
}
static void syn_native(double cn, int narrow, double dev) {
    syn_keep = 1; scale_dev(1.0);
    // the track: (time, MHz) at each resolved step's middle
    size_t nt = 0; double *tc = malloc(nrd * sizeof *tc), *tf = malloc(nrd * sizeof *tf);
    const double sh = narrow ? 2.0 : 0.0;
    for (size_t i = 1; i < nrd; i++) {
        if (rd[i].brk || !syn_kq[i]) continue;
        tc[nt] = 0.5 * (double)(rd[i - 1].t + rd[i].t); tf[nt] = syn_f0 + dev * (syn_fq[i] - syn_f0) + sh;
        if (nt && tc[nt] <= tc[nt - 1]) continue;
        nt++;
    }
    // the receiver's off times: runs of off reads (|z| < 8), from the read before to the read after
    nholes = 0; int hcap = 0;
    if (getenv("RXB_PAT")) { pat_mode = !strcmp(getenv("RXB_PAT"), "pal") ? 2 : !strcmp(getenv("RXB_PAT"), "ntsc2") ? 3 : 1; if (getenv("RXB_PAT_TIP")) pat_tip = atof(getenv("RXB_PAT_TIP")); if (getenv("RXB_PAT_DEV")) pat_dev = atof(getenv("RXB_PAT_DEV")); }
    for (size_t i = 0; i < nrd; i++) {
        const int I = iq_i(rd[i].x), Q = iq_q(rd[i].x);
        if (I * I + Q * Q >= 64) continue;
        size_t j = i; while (j + 1 < nrd && iq_i(rd[j + 1].x) * iq_i(rd[j + 1].x) + iq_q(rd[j + 1].x) * iq_q(rd[j + 1].x) < 64) j++;
        if (nholes == hcap) { hcap = hcap ? 2 * hcap : 256; holes = realloc(holes, (size_t)hcap * sizeof *holes); }
        holes[nholes][0] = i ? rd[i - 1].t + 1 : rd[i].t; holes[nholes][1] = j + 1 < nrd ? rd[j + 1].t - 1 : rd[j].t; nholes++;
        i = j;
    }
    if (pat_mode) nholes = 0;                                       // (the test pattern: no receiver off times)
    // native stream
    const int L = 20; double h[41]; lp_design(narrow ? 5.1 : 8.7, h, L);
    double hw[41], e2 = 0; lp_design(8.7, hw, L); for (int k = 0; k < 41; k++) e2 += hw[k] * hw[k];
    const double A = 64.0, sig = cn < 900 ? sqrt(A * A / pow(10, cn / 10) / e2) : 0;   // (complex noise: sig^2 per native sample)
    nat_n0 = (int64_t)floor((double)rd[0].t * 7.0 / 125.0) - L - 2;
    const int64_t n1 = (int64_t)ceil((double)rd[nrd - 1].t * 7.0 / 125.0) + L + 2;
    nat_len = (size_t)(n1 - nat_n0);
    float *ri = malloc(nat_len * sizeof *ri), *rq = malloc(nat_len * sizeof *rq);
    nat_i = malloc(nat_len * sizeof *nat_i); nat_q = malloc(nat_len * sizeof *nat_q);
    // Where the recording has no reads (the CPU path's line pauses, 1 - 4 us of every line; its receiver-off times) the
    // track is taken from the same place one line earlier (two, three), where that was read: a line is much like the
    // one before (and sync, porch and burst are the same on every line), a straight line across the gap is not (it made
    // ramps of the sync edges that only a reader without pauses saw). The line: NTSC's or PAL's, whichever repeats better.
    trk_tc = tc; trk_tf = tf; trk_n = nt;
    {   // sync leading edges: upward crossings of the middle between the tip (99th percentile) and blanking (90th)
        float *srt = malloc(nt * sizeof *srt); size_t ns_ = 0;
        for (size_t q = 0; q < nt; q += 7) srt[ns_++] = (float)tf[q];
        qsort(srt, ns_, sizeof *srt, cmpf);
        const double thr = 0.5 * (srt[(size_t)(0.99 * ns_)] + srt[(size_t)(0.90 * ns_)]);
        free(srt);
        trk_e = malloc(nt / 8 * sizeof *trk_e + 64); trk_ne = 0;
        for (size_t q = 1; q < nt && trk_ne < nt / 8; q++)
            if (tf[q - 1] < thr && tf[q] >= thr && tc[q] - tc[q - 1] <= 150) {
                const double e_ = tc[q - 1] + (tc[q] - tc[q - 1]) * (thr - tf[q - 1]) / (tf[q] - tf[q - 1]);
                if (!trk_ne || e_ - trk_e[trk_ne - 1] > 4000) trk_e[trk_ne++] = e_;   // (one per sync: 10 us apart at least)
            }
        fprintf(stderr, "rxbench syn: %zu sync edges (threshold %.2f MHz)\n", trk_ne, thr);
    }
    {
        double e[2] = {0, 0}; const double lp[2] = {63.5556 * 400, 64.0 * 400};
        for (int s_ = 0; s_ < 2; s_++) for (size_t q = 1000; q + 1 < nt; q += 97) {
            const double a = trk_at(tc[q] - lp[s_], 0); if (!isnan(a)) e[s_] += fabs(a - tf[q]);
        }
        trk_lp = e[0] <= e[1] ? lp[0] : lp[1];
        fprintf(stderr, "rxbench syn: line %.4f us (repeat error NTSC %.0f, PAL %.0f)\n", trk_lp / 400, e[0], e[1]);
    }
    double ph = 0;
    for (size_t n = 0; n < nat_len; n++) {
        const double t = (double)(nat_n0 + (int64_t)n) * 125.0 / 7.0;
        double f = pat_mode ? pat_at(t) : trk_at(t, 3); if (isnan(f)) f = trk_at(t, 4);
        ph += 2 * M_PI * f / FS; if (ph > M_PI) ph -= 2 * M_PI; else if (ph < -M_PI) ph += 2 * M_PI;
        const double Af = A * fade_gain(t);
        ri[n] = (float)(Af * cos(ph) + sig * M_SQRT1_2 * grand()); rq[n] = (float)(Af * sin(ph) + sig * M_SQRT1_2 * grand());
    }
    double pw = 0; long npw = 0;
    for (size_t n = 0; n < nat_len; n++) {
        double a = 0, b = 0;
        if (n >= (size_t)L && n + L < nat_len) for (int k = -L; k <= L; k++) { a += h[k + L] * ri[n + k]; b += h[k + L] * rq[n + k]; }
        nat_i[n] = (float)a; nat_q[n] = (float)b;
        if ((n & 15) == 0 && !in_hole((double)(nat_n0 + (int64_t)n) * 125.0 / 7.0)) { pw += a * a + b * b; npw++; }
    }
    free(ri); free(rq); free(tc); free(tf);
    const double pc = carrier_power();
    nat_gain = sqrt(pc / (npw ? pw / npw : 1));
    fprintf(stderr, "rxbench syn: %s filter, C/N %.1f dB (wide noise bandwidth), %zu native samples, %d holes, gain %.3f\n",
            narrow ? "narrow" : "wide", cn, nat_len, nholes, nat_gain);
}
static void syn_cpu(int narrow, FILE *o) {
    uint16_t *out = malloc(nrd * sizeof *out);
    for (size_t i = 0; i < nrd; i++) {
        const int I = iq_i(rd[i].x), Q = iq_q(rd[i].x);
        if (i && rd[i].x == rd[i - 1].x) { out[i] = out[i - 1]; continue; }   // (the recording's frozen reads)
        if (I * I + Q * Q < 64) { out[i] = rd[i].x; continue; }
        float a, b; nat_at((double)rd[i].t, narrow, &a, &b);
        uint16_t y = q8(a, b);
        if (i && y == out[i - 1]) y ^= 0x0001;
        out[i] = y;
    }
    size_t k = 0;
    for (int f = 0; f < nfr; f++) {
        if (!fr_ok[f]) continue;
        for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) if (k < nrd) fr[f].ln[16 * L + j] = out[k++];
        fwrite(fr[f].h, 4, 8, o); fwrite(fr[f].ln, 32, fr[f].h[2], o);
    }
    free(out);
}
static void syn_dma(int narrow, FILE *o) {
    const double Tm = getenv("RXB_DMA_T") ? atof(getenv("RXB_DMA_T")) : 24.766, sw = getenv("RXB_DMA_WALK") ? atof(getenv("RXB_DMA_WALK")) : 0.4,
                 hic = getenv("RXB_DMA_HIC") ? atof(getenv("RXB_DMA_HIC")) : 5.0;
    const double t0 = (double)rd[0].t + 0.5, t1 = (double)rd[nrd - 1].t;
    const int K = 4032; static uint8_t buf[46 + 2 * 4096];
    double w = 0; uint32_t seq = 0; int64_t j = 0;
    // (RXB_TRUTH: each read's true k, for ARDSP_DMATRUTH: wide, the native samples since the read before; narrow, the holds)
    const double tq = narrow ? 1.0 / nar_th() : 7.0 / 125.0;
    FILE *truth = getenv("RXB_TRUTH") ? fopen(getenv("RXB_TRUTH"), "wb") : NULL; int64_t tr_last = (int64_t)floor(t0 * tq) - 1;
    while (t0 + (double)j * Tm < t1) {
        uint8_t *p = buf; memcpy(p, "AAD1", 4);
        double tl = 0;
        for (int i = 0; i < K; i++, j++) {
            if ((j & 1023) == 0) w += hic;                          // (the next block's descriptor)
            w = w * (1.0 - 1.0 / 2000.0) + sw * grand();
            const double t = t0 + (double)j * Tm + w; tl = t;
            float a, b; nat_at(t, narrow, &a, &b);
            if (truth) { const int64_t nn = (int64_t)floor(t * tq); const uint8_t kq_ = (uint8_t)(nn - tr_last < 0 ? 0 : nn - tr_last > 9 ? 9 : nn - tr_last); fputc(kq_, truth); tr_last = nn; }
            uint16_t y = in_hole(t) && !(hole_na() > 0) ? 0 : q8(a, b);
            if (!y && !in_hole(t)) y = 1;
            p[46 + 2 * i] = (uint8_t)y; p[47 + 2 * i] = (uint8_t)(y >> 8);
        }
        const uint32_t first = (uint32_t)(j - K), extra = (uint32_t)(urand() * 400), items = (uint32_t)j + extra;
        const uint32_t mc = (uint32_t)(int64_t)(tl + extra * Tm + urand() * 64);
        const uint32_t hv[5] = {seq++, (uint32_t)K, first, mc, items};
        memcpy(p + 4, hv, 20);
        p[24] = narrow ? 31 : 29; p[25] = 0; p[26] = 0; p[27] = 0;
        const uint32_t z4[3] = {0, 0, (uint32_t)(narrow ? 3 : 4) << 8}; memcpy(p + 28, z4, 12);
        memset(p + 40, 0, 6);
        const uint32_t len = 46 + 2 * K; const uint64_t ns = (uint64_t)(tl / 0.4);
        fwrite("AADR", 1, 4, o); fwrite(&len, 4, 1, o); fwrite(&ns, 8, 1, o); fwrite(p, 1, len, o);
    }
    if (truth) fclose(truth);
}
// dma4: the radio's DMA at filter code 4 (22.4 MS/s native, +-8.85 MHz) as the radio lab measured it
// (sessions/2026-12-04/dmaradio/FINDINGS.md, dma16 notes): blocks of RXB_DMA4_B (4094) reads; inside a block every 24
// cycles, after reads 15, 30, 45, ... a longer spacing of 32 or 36 (alternately; 44 at RXB_DMA4_P44, 0.1, of them);
// each read with a small bus wander (bounded random walk, RXB_DMA4_WALK cycles a read, 0.3); between two blocks the
// reload gap (last read to first read) RXB_DMA4_GAP cycles (215) sd 33, with a tail of bus stalls (5 %: 300-500).
// Each read holds the native sample of its time: floor(7 t / 125). AAD1 frames of 4032 reads (mode 29, code 4).
// RXB_DMA4_ZN=1: the zero-copy image's schedule instead (coordinator, 2026-12-04): one block = one frame = 4032 reads,
// 24 cycles a read, 34 after every 30 reads (first after read 32 of a block; 4 % 38, 1 % 42, 0.5 % 50), the block
// change 96 cycles (55 %) or 104 - 114 (43 %) or up to 160 (2 %): holes of 5 - 6 native samples, rarely 7 - 9.
// RXB_TRUTH=FILE: per read one byte, the native samples since the read before (0 for the first read; 255 at most):
// the oracle timeline (frame_dma.inc ARDSP_DMAW_TRUTH).
static void syn_dma4(FILE *o) {
    const int B = getenv("RXB_DMA4_B") ? atoi(getenv("RXB_DMA4_B")) : 4094;
    const double p44 = getenv("RXB_DMA4_P44") ? atof(getenv("RXB_DMA4_P44")) : 0.1, sw = getenv("RXB_DMA4_WALK") ? atof(getenv("RXB_DMA4_WALK")) : 0.3,
                 gm = getenv("RXB_DMA4_GAP") ? atof(getenv("RXB_DMA4_GAP")) : 215.0;
    const double t0 = (double)rd[0].t + 0.5, t1 = (double)rd[nrd - 1].t;
    const int K = 4032; static uint8_t buf[78 + 2 * 4096];
    double tb = t0, w = 0; uint32_t seq = 0; int64_t j = 0; int bi = 0, nh = 0;   // (bi: read in the block; nh: hiccups so far)
    const int zn = getenv("RXB_DMA4_ZN") ? atoi(getenv("RXB_DMA4_ZN")) : 0; const int HL = zn ? 78 : 46;   // (audit: zn = header level 3, mode 37, exact stamps)
    // (the read schedule from its own random sequence (RXB_DMA4_SEED, 1), not the noise's: the noisy stream and its clean
    // reference are read at the same times, so that the score measures the noise and not two schedules)
    const uint64_t rng_keep = rng_s; rng_s = 0x2545F4914F6CDD1Dull ^ (uint64_t)(getenv("RXB_DMA4_SEED") ? atol(getenv("RXB_DMA4_SEED")) : 1) * 0xD1B54A32D192ED03ull;
    FILE *truth = getenv("RXB_TRUTH") ? fopen(getenv("RXB_TRUTH"), "wb") : NULL; int64_t tr_last = -1;
    double t = t0;
    while (t < t1) {
        uint8_t *p = buf; memcpy(p, "AAD1", 4);
        double tl = 0;
        for (int i = 0; i < K; i++, j++) {
            if (j > 0) {
                if (zn == 2) {                                         // (audit: zn as dma16 fitted it on the real tap, on the 2-cycle lattice)
                    if (bi == K) { const double u = urand(); tb = t + (u < 0.61 ? 96 : u < 0.80 ? 106 : u < 0.92 ? 110 : u < 0.97 ? 112 : u < 0.98 ? 108 : 144); bi = 0; w = 0; }
                    else if (bi >= 31 && (bi - 31) % 30 == 0) { const double u = urand(); tb += u < 0.002 ? 50 : u < 0.004 ? 42 : u < 0.006 ? 38 : 34; }
                    else tb += 24;
                } else if (zn) {
                    if (bi == K) { const double u = urand(); tb = t + (u < 0.55 ? 96 : u < 0.98 ? 104 + 10 * urand() : 115 + 45 * urand()); bi = 0; w = 0; }
                    else if (bi >= 32 && (bi - 32) % 30 == 0) { const double u = urand(); tb += u < 0.005 ? 50 : u < 0.015 ? 42 : u < 0.055 ? 38 : 34; }
                    else tb += 24;
                } else if (bi == B) {                                      // (a reload)
                    double g = urand() < 0.05 ? 300 + 200 * urand() : gm + 33 * grand(); if (g < 150) g = 150;
                    tb = t + g; bi = 0; nh = 0; w = 0;
                } else if (bi >= 16 && (bi - 16) % 15 == 0) { tb += urand() < p44 ? 44 : (nh & 1) ? 36 : 32; nh++; }
                else tb += 24;
            }
            w = w * (1.0 - 1.0 / 200.0) + sw * grand();
            t = tb + w; tl = t; bi++;
            float a, b; int nar_ = 0;
            if (nn_have) { int c_ = 0; while (c_ < nsw_n && nsw_t[c_] <= t) c_++; nar_ = c_ & 1; }
            if (nar_) { nat_at_n(t, &a, &b); a *= (float)(nn_gain / nat_gain); b *= (float)(nn_gain / nat_gain); } else nat_at(t, 0, &a, &b);
            {   // RXB_HOLES_OUT=FILE: where a filter change taken at each sweep hole lands ("frame read", as RXB_NARROW_AT's
                // switches: the first read from the hole's start + 2 cycles); rxfile RX_AUTO splices its twins there
                static FILE *ho; static int ho_open, hk_;
                if (!ho_open) { ho_open = 1; if (getenv("RXB_HOLES_OUT")) ho = fopen(getenv("RXB_HOLES_OUT"), "w"); }
                if (ho) {
                    while (hk_ < nholes && holes[hk_][1] - holes[hk_][0] < 6000) hk_++;
                    if (hk_ < nholes && t >= (double)holes[hk_][0] + 2) { fprintf(ho, "%u %d\n", seq, i); fflush(ho); hk_++; }
                }
            }
            if (nn_have) { static int last_ = 0; if (nar_ != last_) { fprintf(stderr, "rxbench syn: %s from frame %u read %d (t %.0f cycles, %.3f s)\n", nar_ ? "NARROW" : "wide", seq, i, t, (t - t0) / 400e6); last_ = nar_; } }
            const int64_t nn = (int64_t)floor(t * 7.0 / 125.0);
            if (truth) { const int64_t k = tr_last < 0 ? 0 : nn - tr_last; fputc((int)(k > 255 ? 255 : k < 0 ? 0 : k), truth); }
            tr_last = nn;
            uint16_t y = in_hole(t) && !(hole_na() > 0) ? 0 : q8(a, b);
            if (!y && !in_hole(t)) y = 1;
            p[HL + 2 * i] = (uint8_t)y; p[HL + 1 + 2 * i] = (uint8_t)(y >> 8);
        }
        const uint32_t first = (uint32_t)(j - K), extra = zn ? 0 : (uint32_t)(urand() * 400), items = (uint32_t)j + extra;
        const uint32_t mc = zn ? (uint32_t)(int64_t)llround(tl) : (uint32_t)(int64_t)(tl + extra * 24.7 + urand() * 64);
        const uint32_t hv[5] = {seq++, (uint32_t)K, first, mc, items};
        memcpy(p + 4, hv, 20);
        p[24] = zn ? 37 : 29; p[25] = 0; p[26] = 0; p[27] = zn ? 3 : 0;
        const uint32_t z4[3] = {0, 0, 4u << 8}; memcpy(p + 28, z4, 12);
        memset(p + 40, 0, (size_t)HL - 40); if (zn) { p[66] = 0xff; p[67] = 0xff; }
        const uint32_t len = (uint32_t)HL + 2 * K; const uint64_t ns = (uint64_t)(tl / 0.4);
        fwrite("AADR", 1, 4, o); fwrite(&len, 4, 1, o); fwrite(&ns, 8, 1, o); fwrite(p, 1, len, o);
    }
    if (truth) fclose(truth);
    rng_s = rng_keep;
}
// dma53: the dual-antenna zero-copy stream (radio image dd2, STREAM mode 53, AAD1 format level 4; sessions/2026-12-04/
// dualdma NOTES 5-8b) on the radio's own read schedule: RXB_D53_SCHED = a d53sched.py file from a counter-source
// recording (per frame its chain bits and every read's spacing: the units' 16- and 32-bit read cadences, the short B
// groups, the unit changes' gaps as the box made them). Two units a frame, A 2016 reads or B 1008; B compacted. Chain A
// reads the native stream made for the C/N; chain B a second one (its own noise), turned by RXB_D53_PH rad plus
// RXB_D53_PHHZ Hz (the paths' phase, moving), times RXB_D53_GB, with each chain's DC (RXB_D53_DCA / RXB_D53_DCB "i,q"
// in LSB; default as measured on dd2: A -0.5,-2.1, B -0.7,-0.45). RXB_D53_BSAME=1: chain B reads chain A's stream
// (no chain change in the data: the schedule alone; the single-antenna reference is dma4 with RXB_DMA4_ZN=1).
// The frame stamp as the radio's: in the next slot's unit 0, 22 .. 68 slot items in (bytes / 2), mcycle at that read.
// RXB_TRUTH as dma4.
static float *nat_bi, *nat_bq; static double nat_bgain;
static void syn_dma53(FILE *o) {
    const char *sp = getenv("RXB_D53_SCHED"); if (!sp) { fprintf(stderr, "rxbench syn dma53: RXB_D53_SCHED\n"); exit(2); }
    FILE *sf = fopen(sp, "rb"); if (!sf) { perror(sp); exit(1); }
    size_t cap = 1 << 16, nf = 0, nr = 0, rcap = 1 << 22; uint32_t *fc = malloc(cap * 4), *fk = malloc(cap * 4), *fs = malloc(cap * 4); uint16_t *sd = malloc(rcap * 2);
    for (uint32_t hd[2]; fread(hd, 4, 2, sf) == 2; ) {
        if (nf == cap) { cap *= 2; fc = realloc(fc, cap * 4); fk = realloc(fk, cap * 4); fs = realloc(fs, cap * 4); }
        if (nr + hd[1] > rcap) { while (nr + hd[1] > rcap) rcap *= 2; sd = realloc(sd, rcap * 2); }
        // (bit 8 of the chain word: the frame's unit stamps follow, u32 r0 | r1 << 16, 0xffff none: d53mk.py's schedules)
        uint32_t sw = 0xffffffffu; if (hd[0] & 0x100u) { if (fread(&sw, 4, 1, sf) != 1) break; }
        if (fread(sd + nr, 2, hd[1], sf) != hd[1]) break;
        fc[nf] = hd[0]; fk[nf] = hd[1]; fs[nf] = sw; nf++; nr += hd[1];
    }
    fclose(sf);
    // RXB_D53_L5=1: format level 5 (image dd3): R, the unit stamps (r, mcycle), the block number. A schedule without
    // stamps (a d53sched.py replay) gets them here: unit u stamped with probability RXB_D53_COV "c0,c1" (default 1,0.79:
    // dd3's random pattern; auto 0.97-0.98, all-A 0.997), at the read after the unit's first (A) / second (B) long
    // spacing, which becomes the CPU's slot (48 cycles if it was shorter). mcycle = the read's time x (1 + RXB_D53_DRIFT
    // ppm, default 0.3) + an offset, + the stamp's own error (sd 1.2 cycles, within +-2 as measured)
    const int l5 = getenv("RXB_D53_L5") && atoi(getenv("RXB_D53_L5"));
    double cov[2] = {1.0, 0.79}; if (getenv("RXB_D53_COV")) sscanf(getenv("RXB_D53_COV"), "%lf,%lf", &cov[0], &cov[1]);
    const double drift = (getenv("RXB_D53_DRIFT") ? atof(getenv("RXB_D53_DRIFT")) : 0.3) * 1e-6;
    const int lev = getenv("RXB_D53_LEV") ? atoi(getenv("RXB_D53_LEV")) : 0;   // (chain levels at 72 / 74: nonzero = auto, probes)
    if (l5) {
        size_t r0 = 0; uint64_t rs_ = 0x9E3779B97F4A7C15ull ^ (uint64_t)(getenv("RXB_DMA4_SEED") ? atol(getenv("RXB_DMA4_SEED")) : 1);
        for (size_t f = 0; f < nf; r0 += fk[f], f++) {
            if (fs[f] != 0xffffffffu || (fc[f] & 0x200u)) continue;   // (the schedule's own; level 7: none)
            const uint32_t cb = fc[f] & 3u, un0 = cb & 1 ? 1008u : 2016u; uint32_t sw = 0;
            for (int u = 0; u < 2; u++) {
                const uint32_t a = u ? un0 : 0, n = u ? fk[f] - un0 : un0, isb = (cb >> u) & 1; uint32_t r = 0xffff;
                rs_ ^= rs_ << 13; rs_ ^= rs_ >> 7; rs_ ^= rs_ << 17;
                if ((double)(rs_ >> 11) * (1.0 / 9007199254740992.0) < cov[u]) {
                    int nl = 0;
                    for (uint32_t i = 1; i < n && i < 200; i++) if (sd[r0 + a + i] > 2 * 28 && ++nl == (isb ? 2 : 1)) { r = i; break; }
                    if (r != 0xffff && sd[r0 + a + r] < 2 * 48) sd[r0 + a + r] = 2 * 48;
                }
                sw |= r << (16 * u);
            }
            fs[f] = sw;
        }
    }
    // RXB_D53_DS=P (with RXB_D53_L5=1): format level 8 (image dd7): dense stamps besides the unit stamps, about every P
    // reads (P x 0.75 .. 1.25) from read 48 of a unit to 64 before its end, each at the read after a long spacing (the
    // CPU's e90 read waits for the DMA's next hiccup), which becomes the CPU's slot (48 cycles if it was shorter); after
    // the unit's own stamp. Per frame: its stamps' read index in the frame (dsi, from dsf[f], dsn[f] of them)
    const int dsp = getenv("RXB_D53_DS") ? atoi(getenv("RXB_D53_DS")) : 0;
    uint32_t *dsf = calloc(nf + 1, 4), *dsn = calloc(nf + 1, 4); uint16_t *dsi = malloc((nf + 1) * 48 * 2); size_t ndsi = 0;
    if (l5 && dsp > 0) {
        size_t r0 = 0; uint64_t rs_ = 0x51ED2705ull ^ (uint64_t)(getenv("RXB_DMA4_SEED") ? atol(getenv("RXB_DMA4_SEED")) : 1);
        for (size_t f = 0; f < nf; r0 += fk[f], f++) {
            dsf[f] = (uint32_t)ndsi;
            if (fc[f] & 0x200u) continue;
            const uint32_t cb = fc[f] & 3u, un0 = cb & 1 ? 1008u : 2016u;
            for (int u = 0; u < 2; u++) {
                const uint32_t a = u ? un0 : 0, n = u ? fk[f] - un0 : un0, ru = (fs[f] >> (16 * u)) & 0xffffu;
                uint32_t pos = 48, nu_ = 0;   // (dd7: 20 a unit at most)
                for (;;) {
                    rs_ ^= rs_ << 13; rs_ ^= rs_ >> 7; rs_ ^= rs_ << 17;
                    uint32_t i = pos; while (i + 64 < n && sd[r0 + a + i] <= 2 * 28) i++;
                    if (i + 64 >= n) break;
                    if (ru == 0xffff || i > ru + 8) {
                        if (sd[r0 + a + i] < 2 * 48) sd[r0 + a + i] = 2 * 48;
                        if (dsn[f] < 40 && nu_ < 20) { dsi[ndsi++] = (uint16_t)(a + i); dsn[f]++; nu_++; }
                    }
                    pos = i + (uint32_t)(dsp * (0.75 + 0.5 * (double)(rs_ >> 11) * (1.0 / 9007199254740992.0)));
                }
            }
        }
    }
    const int same = getenv("RXB_D53_BSAME") && atoi(getenv("RXB_D53_BSAME"));
    const double sjit = getenv("RXB_D53_SJIT") ? atof(getenv("RXB_D53_SJIT")) : 0;   // (dd2's stamps: +-20 cycles IQR)
    // RXB_D53_L3=1: a one-chain schedule (a zero-copy level-3 counter recording, e.g. dma16 zn_e90q: one unit of 4032
    // reads a frame) written as level-3 mode-37 frames: the single-antenna reference on the radio's own schedule
    const int l3 = getenv("RXB_D53_L3") && atoi(getenv("RXB_D53_L3"));
    // RXB_D53_ALLA=1: a one-chain schedule (4032 reads a frame) as level-4 frames of two chain-A units (the level-4 path, no B)
    const int alla = getenv("RXB_D53_ALLA") && atoi(getenv("RXB_D53_ALLA"));
    const double ph0 = getenv("RXB_D53_PH") ? atof(getenv("RXB_D53_PH")) : 2.0, phhz = getenv("RXB_D53_PHHZ") ? atof(getenv("RXB_D53_PHHZ")) : 20.0;
    const double gb = getenv("RXB_D53_GB") ? atof(getenv("RXB_D53_GB")) : 1.0;
    double dca[2] = {-0.5, -2.1}, dcb[2] = {-0.7, -0.45};
    if (getenv("RXB_D53_DCA")) sscanf(getenv("RXB_D53_DCA"), "%lf,%lf", &dca[0], &dca[1]);
    if (getenv("RXB_D53_DCB")) sscanf(getenv("RXB_D53_DCB"), "%lf,%lf", &dcb[0], &dcb[1]);
    const double t0 = (double)rd[0].t + 0.5, t1 = (double)rd[nrd - 1].t;
    // every read's time (the schedule's spacings, a small bus wander as dma4's)
    const uint64_t rng_keep = rng_s; rng_s = 0x2545F4914F6CDD1Dull ^ (uint64_t)(getenv("RXB_DMA4_SEED") ? atol(getenv("RXB_DMA4_SEED")) : 1) * 0xD1B54A32D192ED03ull;
    double *tr = malloc(nr * sizeof *tr); double tb = t0, w = 0;
    // (no wander: the reads sit on the radio's 2-cycle lattice, as the counter recordings show; RXB_D53_WALK cycles a read for a test)
    const double swk = getenv("RXB_D53_WALK") ? atof(getenv("RXB_D53_WALK")) : 0;
    for (size_t i = 0; i < nr; i++) { tb += 0.5 * sd[i]; w = w * (1.0 - 1.0 / 200.0) + swk * grand(); if (sd[i] > 2 * 60) w = 0; tr[i] = tb + w; }
    FILE *truth = getenv("RXB_TRUTH") ? fopen(getenv("RXB_TRUTH"), "wb") : NULL; int64_t tr_last = -1;
    static uint8_t buf[78 + 2 * 4096 + 2 + 6 * 48]; uint32_t seq = 0; size_t r0 = 0; uint32_t nsw = 0; int lastb = 0; uint32_t R7 = 1000;
    const double c7off = getenv("RXB_D53_C7OFF") ? atof(getenv("RXB_D53_C7OFF")) : 1234567.0;
    for (size_t f = 0; f + 1 < nf && tr[r0 + fk[f] - 1] < t1; r0 += fk[f], f++) {
        const uint32_t cb = alla || l3 ? 0u : fc[f] & 3u, k = fk[f];
        if (fc[f] & 0x200u) {
            // format level 7 (image dd6, d7sched.py schedules: bit 9, MA in bits 16-23, MB 24-31): each unit MA / MB
            // segments of [the counter BB+0xe90 (100 MHz, wraps at 1703937) read as two 16-bit items][the data reads]
            const uint32_t ma = (fc[f] >> 16) & 255u, mb = fc[f] >> 24; uint32_t i = 0, w = 0, nd = 0;
            if (!ma || !mb) { fprintf(stderr, "rxbench syn dma53: level-7 frame without MA / MB\n"); exit(2); }
            for (int u = 0; u < 2; u++) {
                const int isb = (cb >> u) & 1; const uint32_t m = isb ? mb : ma, n = (isb ? 1008u : 2016u) / m - 2;
                nsw += isb != lastb; lastb = isb;
                for (uint32_t q = 0; q < m && i < k; q++) {
                    const double tc = tr[r0 + i++] * (1.0 + drift) + c7off;
                    const uint32_t c = (uint32_t)((uint64_t)floor(tc / 4.0) % 1703937u);
                    buf[78 + 2 * w] = (uint8_t)c; buf[79 + 2 * w] = (uint8_t)(c >> 8); buf[80 + 2 * w] = (uint8_t)(c >> 16); buf[81 + 2 * w] = (uint8_t)(c >> 24); w += 2;
                    for (uint32_t r = 0; r < n && i < k; r++, i++, w++, nd++) {
                        const double t = tr[r0 + i]; float a, b; uint16_t y;
                        if (!isb || same) { nat_at(t, 0, &a, &b); y = in_hole(t) ? 0 : mk_iq(nat_gain * a + dca[0], nat_gain * b + dca[1]); }
                        else {
                            float *ki = nat_i, *kq = nat_q; nat_i = nat_bi; nat_q = nat_bq; nat_at(t, 0, &a, &b); nat_i = ki; nat_q = kq;
                            const double ph = ph0 + 2 * M_PI * phhz * t / 400e6, cs = cos(ph), sn = sin(ph), g = gb * nat_bgain;
                            y = in_hole(t) ? 0 : mk_iq(g * (cs * a - sn * b) + dcb[0], g * (sn * a + cs * b) + dcb[1]);
                        }
                        if (!y && !in_hole(t)) y = 1;
                        const int64_t nn = (int64_t)floor(t * 7.0 / 125.0);
                        if (truth) { const int64_t kq_ = tr_last < 0 ? 0 : nn - tr_last; fputc((int)(kq_ > 255 ? 255 : kq_ < 0 ? 0 : kq_), truth); }
                        tr_last = nn;
                        buf[78 + 2 * w] = (uint8_t)y; buf[79 + 2 * w] = (uint8_t)(y >> 8);
                    }
                }
            }
            if (i != k) { fprintf(stderr, "rxbench syn dma53: level-7 frame %zu: %u items, the layout says %u\n", f, k, i); exit(2); }
            const uint32_t mcf = (uint32_t)(int64_t)(tr[r0 + k - 1] * (1.0 + drift) + 123456.0);
            const uint32_t hv[5] = {seq++, w, R7, mcf, 0};
            memcpy(buf, "AAD1", 4); memcpy(buf + 4, hv, 20);
            buf[24] = 53; buf[25] = (uint8_t)(cb | 4 | 0x20); buf[26] = 0; buf[27] = 7;
            memset(buf + 28, 0, 50);
            buf[44] = buf[45] = buf[54] = buf[55] = 0xff;                 // (no CPU stamps)
            buf[66] = 0x40; buf[67] = 0; buf[76] = (uint8_t)nsw; buf[77] = (uint8_t)(nsw >> 8);
            { const uint32_t b = (uint32_t)f; memcpy(buf + 58, &b, 4); } buf[62] = (uint8_t)ma; buf[63] = (uint8_t)mb;
            if (lev) { buf[72] = buf[74] = (uint8_t)lev; }
            R7 += nd;
            const uint32_t len = 78 + 2 * w; const uint64_t ns = (uint64_t)(tr[r0 + k - 1] / 0.4);
            fwrite("AADR", 1, 4, o); fwrite(&len, 4, 1, o); fwrite(&ns, 8, 1, o); fwrite(buf, 1, len, o);
            continue;
        }
        for (uint32_t i = 0; i < k; i++) {
            const double t = tr[r0 + i]; const int isb = l3 ? 0 : (cb >> (i < (cb & 1 ? 1008u : 2016u) ? 0 : 1)) & 1;
            float a, b; uint16_t y;
            if (!isb || same) { nat_at(t, 0, &a, &b); y = in_hole(t) ? 0 : mk_iq(nat_gain * a + dca[0], nat_gain * b + dca[1]); }
            else {
                float *ki = nat_i, *kq = nat_q; nat_i = nat_bi; nat_q = nat_bq; nat_at(t, 0, &a, &b); nat_i = ki; nat_q = kq;
                const double ph = ph0 + 2 * M_PI * phhz * t / 400e6, c = cos(ph), s = sin(ph), g = gb * nat_bgain;
                y = in_hole(t) ? 0 : mk_iq(g * (c * a - s * b) + dcb[0], g * (s * a + c * b) + dcb[1]);
            }
            if (!y && !in_hole(t)) y = 1;
            if (i == 0 || (i == (cb & 1 ? 1008u : 2016u))) { nsw += isb != lastb; lastb = isb; }
            const int64_t nn = (int64_t)floor(t * 7.0 / 125.0);
            if (truth) { const int64_t kq_ = tr_last < 0 ? 0 : nn - tr_last; fputc((int)(kq_ > 255 ? 255 : kq_ < 0 ? 0 : kq_), truth); }
            tr_last = nn;
            buf[78 + 2 * i] = (uint8_t)y; buf[79 + 2 * i] = (uint8_t)(y >> 8);
        }
        // the stamp: in slot f + 1, unit 0, o slot items in
        const uint32_t ob = 22 + (uint32_t)(urand() * 47), nb = alla || l3 ? 0u : fc[f + 1] & 1u, rs = nb ? ob / 2 - 1 : ob;
        const uint32_t items = (uint32_t)((f + 1) * 4032u + ob), mc = (uint32_t)(int64_t)(tr[r0 + k + rs - 1] + 4 * urand() + sjit * (2 * urand() - 1));
        const uint32_t hv[5] = {seq++, k, (uint32_t)(f * 4032u), mc, items};
        memcpy(buf, "AAD1", 4); memcpy(buf + 4, hv, 20);
        buf[24] = l3 ? 37 : 53; buf[25] = (uint8_t)(l3 ? 0 : cb | (cb ? 4 : 0)); buf[26] = 0; buf[27] = l3 ? 3 : 4;
        memset(buf + 28, 0, 50);
        buf[66] = 0x40; buf[67] = 0;                                   // (guarded)
        buf[76] = (uint8_t)nsw; buf[77] = (uint8_t)(nsw >> 8);
        if (l5) {
            // (level 5: R, the unit stamps, the block number; the frame's mcycle at its last read)
            const uint32_t R = (uint32_t)(r0 + 1000u), un0 = cb & 1 ? 1008u : 2016u, mcf = (uint32_t)(int64_t)(tr[r0 + k - 1] * (1.0 + drift) + 123456.0);
            memcpy(buf + 12, &R, 4); memcpy(buf + 16, &mcf, 4); memset(buf + 20, 0, 4); buf[27] = 5;
            for (int u = 0; u < 2; u++) {
                const uint32_t r = (fs[f] >> (16 * u)) & 0xffffu; uint32_t mc = 0;
                if (r != 0xffff) {
                    double e = 1.2 * grand(); e = e > 2 ? 2 : e < -2 ? -2 : e;
                    mc = (uint32_t)(int64_t)llround(tr[r0 + (u ? un0 : 0) + r] * (1.0 + drift) + 123456.0 + e);
                }
                buf[u ? 54 : 44] = (uint8_t)r; buf[u ? 55 : 45] = (uint8_t)(r >> 8); memcpy(buf + (u ? 50 : 46), &mc, 4);
            }
            const uint32_t b = (uint32_t)f; memcpy(buf + 58, &b, 4);
            if (lev) { buf[72] = buf[74] = (uint8_t)lev; }
        }
        uint32_t len = 78 + 2 * k;
        if (l5 && dsp > 0) {   // (level 8: the dense stamps after the samples: u16 count, u16 read index in the frame, u32 mcycle)
            buf[27] = 8; uint8_t *tb = buf + 78 + 2 * k; const uint32_t nd = dsn[f];
            tb[0] = (uint8_t)nd; tb[1] = (uint8_t)(nd >> 8);
            for (uint32_t i = 0; i < nd; i++) {
                const uint32_t j = dsi[dsf[f] + i]; double e = 1.2 * grand(); e = e > 2 ? 2 : e < -2 ? -2 : e;
                const uint32_t mc = (uint32_t)(int64_t)llround(tr[r0 + j] * (1.0 + drift) + 123456.0 + e);
                tb[2 + 6 * i] = (uint8_t)j; tb[3 + 6 * i] = (uint8_t)(j >> 8); memcpy(tb + 4 + 6 * i, &mc, 4);
            }
            len += 2 + 6 * nd;
        } const uint64_t ns = (uint64_t)(tr[r0 + k - 1] / 0.4);
        fwrite("AADR", 1, 4, o); fwrite(&len, 4, 1, o); fwrite(&ns, 8, 1, o); fwrite(buf, 1, len, o);
    }
    if (truth) fclose(truth);
    fprintf(stderr, "rxbench syn dma53: %zu schedule frames, %u chain changes\n", nf, nsw);
    free(tr); free(fc); free(fk); free(fs); free(sd); free(dsf); free(dsn); free(dsi); rng_s = rng_keep;
}
// DMA recordings (AADR records of AAD1 frames) for decode
typedef struct { uint8_t *p; uint32_t len; } dfr_t;
static dfr_t *dfr; static int ndfr;
static int load_dma(const char *path) {
    FILE *in = fopen(path, "rb"); if (!in) { perror(path); exit(1); }
    uint32_t h[4]; int cap = 0;
    while (fread(h, 4, 4, in) == 4 && h[0] == 0x52444141u) {
        uint8_t *b = malloc(h[1] + 2);
        if (!b || fread(b, 1, h[1], in) != h[1]) { free(b); break; }
        if (ndfr == cap) { cap = cap ? 2 * cap : 1024; dfr = realloc(dfr, (size_t)cap * sizeof *dfr); }
        dfr[ndfr].p = b; dfr[ndfr].len = h[1]; ndfr++;
    }
    fclose(in);
    return ndfr;
}
static int is_dma(const char *path) {
    FILE *in = fopen(path, "rb"); char m[4] = {0}; if (!in) return 0;
    const int r = fread(m, 1, 4, in) == 4 && !memcmp(m, "AADR", 4); fclose(in); return r;
}
static uint32_t dma_mc(int f) { ardsp_dmahdr_t h; const uint16_t *s; return ardsp_dma_parse(dfr[f].p, (int)dfr[f].len, &h, &s) ? h.mcycle : 0; }

// ---------------------------------------------------------------- decode
typedef struct { uint32_t no, lines, solid, frm, lse; uint8_t *y; } fld_t;         // frm: the stream frame it was made in; lse: its last line's start (grid samples)
typedef struct { double ls; int32_t frm; int16_t fl; uint8_t synced, solid; } lin_t;
static fld_t *fl_; static int nfl, cfl;                            // fields of this decode
static lin_t *li; static size_t nli, cli;                          // lines of this decode
static ardsp_t *gd;
// comparison (run): reference loaded from file
static fld_t *rf; static int nrf, ref_first; static lin_t *rl; static size_t nrl;
typedef struct { int x0, x1, y0, y1, ink; } box_t;
static box_t *bx; static int nbx;
static double se_y, n_px, se_big, n_big; static long glyph_n, glyph_bad, ncmp, nsolid_f;
static long n_click[2];                     // clicks: runs of pixels 64+ levels off the clean decode, white / black
static int cur_frm, onset;                                         // the frame being decoded; the first noisy frame

// the reference's field at the same place in the stream: a field is known by where its last line started (the grid is
// the stream's time, the same in both decodes; field numbers are not: one more or fewer re-anchoring shifts them all)
static const fld_t *ref_field(uint32_t lse, uint32_t lines) {
    int lo = 0, hi = nrf;
    while (lo < hi) { const int m = (lo + hi) / 2; if (rf[m].lse + 100 < lse) lo = m + 1; else hi = m; }
    for (int k = lo; k < nrf && rf[k].lse <= lse + 100; k++) if (rf[k].lines == lines) return &rf[k];
    return NULL;
}
static void hlog_read(int solid);
static int solid_now(void) { ardsp_stats_t s; ardsp_stats(gd, &s); return s.locked && s.solid && s.lev_ok; }
static int keep_fields;
static void on_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)pal; (void)line_us; (void)parity;
    const int solid = solid_now();
    hlog_read(solid);
    const uint32_t lse = nli ? (uint32_t)li[nli - 1].ls : 0;
    if (cur_frm < onset) return;
    nsolid_f += solid;
    if (keep_fields) {
        if (nfl == cfl) { cfl = cfl ? 2 * cfl : 256; fl_ = realloc(fl_, (size_t)cfl * sizeof *fl_); }
        fld_t *f = &fl_[nfl++]; f->no = (uint32_t)no; f->lines = (uint32_t)lines; f->solid = (uint32_t)solid; f->frm = (uint32_t)cur_frm; f->lse = lse;
        f->y = malloc((size_t)lines * ARDSP_COLS); memcpy(f->y, luma, (size_t)lines * ARDSP_COLS);
        return;
    }
    const fld_t *r = ref_field(lse, (uint32_t)lines);
    if (!r || !r->solid) return;
    ncmp++;
    for (int y = 4; y < lines - 4; y++) {                          // the picture: rows 4 .. lines-4, columns 16 .. 703
        const uint8_t *a = luma + y * ARDSP_COLS, *b = r->y + y * ARDSP_COLS;
        int run = 0;
        for (int x = 16; x < 704; x++) {
            const int dd = (int)a[x] - (int)b[x]; se_y += (double)dd * dd;
            if (dd >= 64 || dd <= -64) { se_big += (double)dd * dd; n_big++; const int s_ = dd > 0 ? 1 : 2; if (run != s_) n_click[s_ - 1]++; run = s_; } else run = 0;
        }
        n_px += 688;
    }
    for (int k = 0; k < nbx; k++) {                                // OSD glyphs: ink (>= 128) against the reference's
        const box_t *g = &bx[k]; if (g->y1 >= lines) continue;
        int ink = 0, bad = 0;
        for (int y = g->y0; y <= g->y1; y++) for (int x = g->x0; x <= g->x1; x++) {
            const int rb = r->y[y * ARDSP_COLS + x] >= 128, nb = luma[y * ARDSP_COLS + x] >= 128;
            ink += rb; bad += rb != nb;
        }
        if (ink < 6) continue;                                     // (the glyph is not in this field's reference)
        glyph_n++; glyph_bad += 4 * bad > ink;                     // wrong: more than a quarter of its ink pixels' worth flipped
    }
}
// the engine's per-line log (ARDSP_HLOG), read back after every frame
static FILE *hl_r; static char hl_path[256]; static float *li_er; static size_t cli_er;   // (li_er: each line's sync edge error, grid samples)
static void hlog_read(int solid) {
    char b[512];
    fflush(NULL);
    while (fgets(b, sizeof b, hl_r)) {
        unsigned long long sl; int syn, fln; double ls, er, te, ll;
        if (sscanf(b, "%llu %d %lf %lf %lf %lf %d", &sl, &syn, &ls, &er, &te, &ll, &fln) != 7) continue;
        if (nli == cli) { cli = cli ? 2 * cli : 65536; li = realloc(li, cli * sizeof *li); }
        if (nli == cli_er) { cli_er = cli_er ? 2 * cli_er : 65536; li_er = realloc(li_er, cli_er * sizeof *li_er); }
        li_er[nli] = (float)er;
        lin_t *l = &li[nli++]; l->ls = ls; l->frm = cur_frm; l->fl = (int16_t)(fln < -30000 ? -30000 : fln > 30000 ? 30000 : fln); l->synced = (uint8_t)syn; l->solid = (uint8_t)solid;
    }
    clearerr(hl_r);
}
typedef struct { int frames, lossn, relock_n, censored, first_frm; double t_s, first_ms, relock_sum, relock_max, cn_est, weak_pct, onset_ms; long fields, solid_fields, hlost; } dec_t;
static dec_t decode(void) {
    dec_t r; memset(&r, 0, sizeof r); r.first_ms = -1; r.first_frm = -1;
    // as rxfile: the boot check of the level window on (a recording starts wherever the receiver was)
    setenv("ARDSP_BOOTCHK", "1", 0); setenv("ARDSP_BOOTCHK_MHZ", "0.5", 0);
    snprintf(hl_path, sizeof hl_path, "%s/rxbench.%d.hlog", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    setenv("ARDSP_HLOG", hl_path, 1);
    gd = ardsp_new(getenv("RXB_FS") ? atof(getenv("RXB_FS")) : 8.4e6, on_field, NULL, NULL);   // (RXB_FS: the grid rate, for the DMA wide stage; 8.4e6 as the engine)
    hl_r = fopen(hl_path, "r"); if (!hl_r) { perror(hl_path); exit(1); }
    if (getenv("RX_STD")) ardsp_set_standard(gd, atoi(getenv("RX_STD")));
    if (getenv("RX_WEAK")) ardsp_set_weak_assist(gd, atoi(getenv("RX_WEAK")));
    // RX_WEAKDEC=rlev,cr,lowsync (0 / 1 each): the weak-signal decoder's parts as the receiver's menu sets them
    // (ardsp_set_weak_decoder; 0,0,0 = the menu's default); RX_NCOLOUR=0/1: the narrow filter's colour (ardsp_set_narrow_colour)
    if (getenv("RX_WEAKDEC")) { int a_ = -1, b_ = -1, c_ = -1; sscanf(getenv("RX_WEAKDEC"), "%d,%d,%d", &a_, &b_, &c_); ardsp_set_weak_decoder(gd, a_, b_, c_); }
    if (getenv("RX_NCOLOUR")) ardsp_set_narrow_colour(gd, atoi(getenv("RX_NCOLOUR")));
    static ardsp_smp_t sm[16384]; ardsp_tb3_t tb; memset(&tb, 0, sizeof tb);
    uint64_t tcyc = 0; uint32_t last = 0; int prev = 0, ever = 0; double t_loss = 0, cn_sum = 0; long weak_n = 0;
    static ardsp_tbd_t tbd;
    for (int f = 0; f < (ndfr ? ndfr : nfr); f++) {
        cur_frm = f;
        uint32_t stamp;
        if (ndfr) {                                                // (a DMA recording: the DMA stage 1)
            ardsp_dmahdr_t dh; const uint16_t *ds;
            if (!ardsp_dma_parse(dfr[f].p, (int)dfr[f].len, &dh, &ds)) continue;
            { static ardsp_dmal4_t l4; ardsp_dma_l4(&l4, &dh); }
            const int m = ardsp_frame_dma(gd, &tbd, &dh, ds, sm, 16384);
            ardsp_push_block(gd, sm, m); stamp = dh.mcycle;
        } else {
            tb_from(&tb, fr[f].h);
            const int m = ardsp_frame_v3(gd, &tb, fr[f].ln, (int)fr[f].h[2], fr[f].h[3], sm, 16384);
            ardsp_push_block(gd, sm, m); stamp = fr[f].h[3];
        }
        if (f) tcyc += (uint32_t)(stamp - last);
        last = stamp;
        const double tms = tcyc / 400e3;
        ardsp_stats_t s; ardsp_stats(gd, &s);
        const int lk = s.locked && s.solid && s.lev_ok;
        hlog_read(lk);
        if (f == onset) r.onset_ms = tms;
        if (lk && !ever) { ever = 1; r.first_ms = tms; r.first_frm = f; }
        if (f >= onset) {                                          // (lock events and averages: from the noise on)
            if (!lk && prev) { r.lossn++; t_loss = tms; }
            if (lk && !prev && ever && r.lossn > r.relock_n) { const double dt = tms - t_loss; r.relock_n++; r.relock_sum += dt; if (dt > r.relock_max) r.relock_max = dt; }
            cn_sum += s.cn_db; weak_n += s.weak_active; r.frames++;
        }
        prev = lk;
    }
    if (r.lossn > r.relock_n) { r.censored = 1; const double dt = tcyc / 400e3 - t_loss; if (dt > r.relock_max) r.relock_max = dt; }
    ardsp_stats_t s; ardsp_stats(gd, &s);
    r.t_s = tcyc / 400e6; r.cn_est = r.frames ? cn_sum / r.frames : 0; r.weak_pct = r.frames ? 100.0 * weak_n / r.frames : 0;
    r.fields = (long)s.fields; r.hlost = (long)s.hlost; r.solid_fields = nsolid_f;
    fclose(hl_r); unlink(hl_path);
    return r;
}

// ---------------------------------------------------------------- reference file
static void write_ref(const char *path, const dec_t *r) {
    FILE *o = fopen(path, "wb"); if (!o) { perror(path); exit(1); }
    const uint32_t hd[6] = {0x46455244u, (uint32_t)nfl, (uint32_t)nli, (uint32_t)r->solid_fields, (uint32_t)r->first_frm, (uint32_t)nfr};
    fwrite(hd, 4, 6, o);
    for (int k = 0; k < nfl; k++) { fwrite(&fl_[k], 4, 5, o); fwrite(fl_[k].y, 1, (size_t)fl_[k].lines * ARDSP_COLS, o); }
    fwrite(li, sizeof *li, nli, o);
    fclose(o);
}
static void read_ref(const char *path) {
    FILE *in = fopen(path, "rb"); if (!in) { perror(path); exit(1); }
    uint32_t hd[6];
    if (fread(hd, 4, 6, in) != 6 || hd[0] != 0x46455244u) { fprintf(stderr, "%s: not a reference\n", path); exit(1); }
    nrf = (int)hd[1]; rf = calloc((size_t)nrf, sizeof *rf); ref_first = (int)hd[4];
    for (int k = 0; k < nrf; k++) {
        if (fread(&rf[k], 4, 5, in) != 5) exit(1);
        rf[k].y = malloc((size_t)rf[k].lines * ARDSP_COLS);
        if (fread(rf[k].y, 1, (size_t)rf[k].lines * ARDSP_COLS, in) != (size_t)rf[k].lines * ARDSP_COLS) exit(1);
    }
    nrl = hd[2]; rl = malloc(nrl * sizeof *rl);
    if (fread(rl, sizeof *rl, nrl, in) != nrl) exit(1);
    fclose(in);
    // fields in order of their number (for the search)
    for (int a = 1; a < nrf; a++) { fld_t t = rf[a]; int b = a - 1; while (b >= 0 && rf[b].lse > t.lse) { rf[b + 1] = rf[b]; b--; } rf[b + 1] = t; }
}
// OSD glyphs: bright strokes (>= 180) with a dark outline (<= 70 within 5 pixels on the row) at the same place in 90 %
// of the reference's solid fields; each 8-connected group of such pixels is one glyph (a character or part of one)
static void find_glyphs(void) {
    static uint16_t cnt[ARDSP_MAX_FIELD_LINES][ARDSP_COLS]; static uint8_t m[ARDSP_MAX_FIELD_LINES][ARDSP_COLS];
    int ns = 0, minl = ARDSP_MAX_FIELD_LINES;
    for (int k = 0; k < nrf; k++) {
        if (!rf[k].solid) continue;
        ns++; if ((int)rf[k].lines < minl) minl = (int)rf[k].lines;
        for (int y = 4; y < (int)rf[k].lines - 4; y++) {
            const uint8_t *p = rf[k].y + y * ARDSP_COLS;
            for (int x = 21; x < 699; x++) {
                if (p[x] < 180) continue;
                int dark = 0; for (int d = -5; d <= 5; d++) if (p[x + d] <= 70) { dark = 1; break; }
                cnt[y][x] += (uint16_t)dark;
            }
        }
    }
    if (!ns) return;
    for (int y = 0; y < ARDSP_MAX_FIELD_LINES; y++) for (int x = 0; x < ARDSP_COLS; x++) m[y][x] = cnt[y][x] * 10 >= ns * 9 && y < minl - 4;
    static int st[ARDSP_MAX_FIELD_LINES * ARDSP_COLS];
    for (int y = 0; y < ARDSP_MAX_FIELD_LINES; y++) for (int x = 0; x < ARDSP_COLS; x++) {
        if (!m[y][x]) continue;
        box_t b = {x, x, y, y, 0}; int sp = 0; st[sp++] = y * ARDSP_COLS + x; m[y][x] = 0;
        while (sp) {
            const int v = st[--sp], vy = v / ARDSP_COLS, vx = v % ARDSP_COLS; b.ink++;
            b.x0 = vx < b.x0 ? vx : b.x0; b.x1 = vx > b.x1 ? vx : b.x1; b.y0 = vy < b.y0 ? vy : b.y0; b.y1 = vy > b.y1 ? vy : b.y1;
            for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                const int ny = vy + dy, nx = vx + dx;
                if (ny >= 0 && ny < ARDSP_MAX_FIELD_LINES && nx >= 0 && nx < ARDSP_COLS && m[ny][nx]) { m[ny][nx] = 0; st[sp++] = ny * ARDSP_COLS + nx; }
            }
        }
        if (b.ink < 6 || b.x1 - b.x0 > 40 || b.y1 - b.y0 > 14) continue;
        b.x0 = b.x0 > 17 ? b.x0 - 1 : 16; b.x1 = b.x1 < 702 ? b.x1 + 1 : 703; b.y0 = b.y0 > 4 ? b.y0 - 1 : 4; b.y1++;
        bx = realloc(bx, (size_t)(nbx + 1) * sizeof *bx); bx[nbx++] = b;
    }
}
static int cmp_ls(const void *a, const void *b) { const double x = ((const lin_t *)a)->ls, y = ((const lin_t *)b)->ls; return x < y ? -1 : x > y; }

// ---------------------------------------------------------------- events (time to picture)
// rxbench event REC.bin cn seed KIND [args] : what a pilot sees, timed from the moment the signal is there to the first
// field of a right picture. The recording is repeated without a break in the camera's timing (each copy a whole number
// of video frames long, its stamps moved on by exactly that time: the line and field phase run on as a real
// transmitter's would), so losses of any length can be made. Kinds (times in ms of stream):
//   cold               the receiver starts on the signal (stream start)
//   retune T           ardsp_retune() at T, the signal stays (a channel change to a live channel; the radio's own
//                      retune time is not in it)
//   drop T D           the carrier gone (noise only, the receiver's gain held) from T for D ms, then back
//   appear N           noise only for the first N ms, then the signal (VTX switched on, or coming into range)
//   chan T D           noise from T for D ms with ardsp_retune() at T and again at T + D (away to an empty channel, back)
// The picture of each field is scored against a clean decode of the same stretch of the recording (a warm one: the
// same frames decoded clean with the same history; cold: warm), luma PSNR; a field is "right" from min(its run's steady PSNR - 4, 20 dB) on, steady = median of the
// run's last 40 % of fields. Prints one line of key=value: times from the event (signal back) to the first lock
// (t_lock), the tracker's stages, the first field handed out under lock (t_field), the first right field (t_ok), the
// picture flag (t_solid), vertical lock (t_vlock); the time locked while there was only noise (false_ms).
typedef struct { int src, copy, noise; } vfr_t;
static double ev_lcyc;                                             // the camera's line period (radio cycles)
static int ev_flines;                                              // lines of a video frame (525 / 625)
static frm_t *sfr; static int nsfr;                                // the source recording
static double ev_ms(int f) { return (double)(uint32_t)(fr[f].h[3] - fr[0].h[3]) / 400e3; }
static void ev_build(const vfr_t *v, int n, double D) {            // fr[] = the virtual frames
    fr = calloc((size_t)n, sizeof *fr); nfr = n;
    for (int i = 0; i < n; i++) {
        const frm_t *s = &sfr[v[i].src]; const uint32_t sh = (uint32_t)(int64_t)llround(D * v[i].copy);
        memcpy(fr[i].h, s->h, sizeof s->h); fr[i].h[3] += sh; fr[i].h[4] += sh;
        fr[i].ln = malloc((size_t)s->h[2] * 32); memcpy(fr[i].ln, s->ln, (size_t)s->h[2] * 32);
        for (uint32_t L = 0; L < s->h[2]; L++) fr[i].ln[16 * L] = (uint16_t)(fr[i].ln[16 * L] + (uint16_t)sh);
    }
}
static void ev_snow(int f, double pc) {                            // frame f: noise only, at the carrier's power
    const uint8_t *chl = line_chain(f); const double sig = sqrt(pc / 2);
    uint16_t prev_in = fr[f].ln[1], prev_out = prev_in;
    for (uint32_t L = 0; L < fr[f].h[2]; L++) for (int j = 1; j < 16; j++) {
        uint16_t *p = &fr[f].ln[16 * L + j]; const uint16_t x = *p;
        const int frozen = (L || j > 1) && x == prev_in; prev_in = x;
        const int I = iq_i(x), Q = iq_q(x);
        if (frozen) { *p = prev_out; continue; }
        if (I * I + Q * Q < 64) { prev_out = x; continue; }
        // (RXB_DEAD=1: nothing at all, the receiver's gain at 0 as with the box's gain hook: every read the same, the
        // DC point, which the stream takes for the capture's pauses: no samples)
        static int dead = -1; if (dead < 0) dead = getenv("RXB_DEAD") ? atoi(getenv("RXB_DEAD")) : 0;
        if (dead) { *p = mk_iq(dc_i[chl[L]], dc_q[chl[L]]); prev_out = *p; continue; }
        uint16_t y = mk_iq(dc_i[chl[L]] + sig * grand(), dc_q[chl[L]] + sig * grand());
        if (y == prev_out) y ^= 0x0001;
        *p = y; prev_out = y;
    }
}
typedef struct { int src, lines; uint8_t *y; } evref_t;
static evref_t *evr; static int nevr, cevr, ev_keep, ev_src, ev_pic_n; static double ev_t, ev_te, ev_tfield = -1, ev_tok_c = -1;
typedef struct { double t, psnr; int pic; } evf_t;
static evf_t *evf; static int nevf, cevf;
static void ev_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)pal; (void)line_us; (void)parity; (void)no;
    ardsp_stats_t s; ardsp_stats(gd, &s);
    if (ev_keep) {                                                 // the reference: warm fields, by source frame
        if (!s.locked || !s.solid) return;
        if (nevr == cevr) { cevr = cevr ? 2 * cevr : 512; evr = realloc(evr, (size_t)cevr * sizeof *evr); }
        evref_t *r = &evr[nevr++]; r->src = ev_src; r->lines = lines; r->y = malloc((size_t)lines * ARDSP_COLS); memcpy(r->y, luma, (size_t)lines * ARDSP_COLS);
        return;
    }
    if (nevf == cevf) { cevf = cevf ? 2 * cevf : 512; evf = realloc(evf, (size_t)cevf * sizeof *evf); }
    evf_t *e = &evf[nevf++]; e->t = ev_t; e->pic = s.locked; e->psnr = -1;
    if (!s.locked) return;
    const evref_t *r = NULL;
    for (int k = 0; k < nevr; k++) if (abs(evr[k].lines - lines) <= 1 && abs(evr[k].src - ev_src) <= 1 && (!r || abs(evr[k].src - ev_src) < abs(r->src - ev_src))) r = &evr[k];
    if (!r) return;
    // (the best of the picture in place and one row up or down: a first field a line off - the provisional vertical
    // anchor, until the exact one - is a picture)
    double best = -1;
    for (int dy = -1; dy <= 1; dy++) {
        double se = 0, np = 0;
        for (int y = 4; y < (lines < r->lines ? lines : r->lines) - 4; y++) {
            const uint8_t *a = luma + y * ARDSP_COLS, *b = r->y + (y + dy) * ARDSP_COLS;
            for (int x = 16; x < 704; x++) { const int dd = (int)a[x] - (int)b[x]; se += (double)dd * dd; }
            np += 688;
        }
        const double ps = se > 0 ? 10 * log10(255.0 * 255 * np / se) : 99;
        if (ps > best) best = ps;
    }
    e->psnr = best;
    if (getenv("RXB_DIFF")) {                                      // (what differs: mean level, and the best shift of a few pixels / rows)
        double md = 0, np = (double)(lines - 8) * 688; for (int y = 4; y < lines - 4; y++) for (int x = 16; x < 704; x++) md += (int)luma[y * ARDSP_COLS + x] - (int)r->y[y * ARDSP_COLS + x];
        double best = 1e30; int bx_ = 0, by_ = 0;
        for (int dy = -2; dy <= 2; dy++) for (int dx = -4; dx <= 4; dx++) {
            double s2 = 0; for (int y = 8; y < lines - 8; y++) for (int x = 24; x < 696; x++) { const int dd = (int)luma[y * ARDSP_COLS + x] - (int)r->y[(y + dy) * ARDSP_COLS + x + dx]; s2 += (double)dd * dd; }
            if (s2 < best) { best = s2; bx_ = dx; by_ = dy; }
        }
        fprintf(stderr, "diff t %.1f mean %+.2f best shift x %+d y %+d psnr there %.1f\n", ev_t, md / np, bx_, by_, 10 * log10(255.0 * 255 * (lines - 16) * 672.0 / best));
    }
}
static int cmpd(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
static int event_main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "rxbench event REC.bin cn seed KIND [args] (cold | retune T | drop T D | appear N | chan T D)\n"); return 2; }
    const double cn = atof(argv[3]); const long seed = atol(argv[4]); const char *kind = argv[5];
    const double A1 = argc > 6 ? atof(argv[6]) : 0, A2 = argc > 7 ? atof(argv[7]) : 0;
    const double tail = getenv("RXB_TAIL") ? atof(getenv("RXB_TAIL")) : 800;   // ms of signal after the event
    sfr = fr; nsfr = nfr;
    // 1. the camera's line period: a clean decode of the recording, its line starts (grid samples) against the line count
    {
        snprintf(hl_path, sizeof hl_path, "%s/rxbench.%d.hlog", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
        setenv("ARDSP_HLOG", hl_path, 1);
        ardsp_t *d = ardsp_new(8.4e6, NULL, NULL, NULL); unsetenv("ARDSP_HLOG");
        static ardsp_smp_t sm[16384]; ardsp_tb3_t tb; memset(&tb, 0, sizeof tb);
        for (int f = 0; f < nfr; f++) { tb_from(&tb, fr[f].h); const int m = ardsp_frame_v3(d, &tb, fr[f].ln, (int)fr[f].h[2], fr[f].h[3], sm, 16384); ardsp_push_block(d, sm, m); }
        ardsp_stats_t s; ardsp_stats(d, &s); ev_flines = s.pal ? 625 : 525;
        fflush(NULL); FILE *h = fopen(hl_path, "r"); char b[512];
        double sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0; static double xs[400000], ys[400000]; int nn = 0;
        while (h && fgets(b, sizeof b, h)) {
            unsigned long long sl; int syn; double ls;
            if (sscanf(b, "%llu %d %lf", &sl, &syn, &ls) == 3 && syn && nn < 400000) { xs[nn] = (double)sl; ys[nn] = ls; nn++; }
        }
        if (h) fclose(h);
        unlink(hl_path); ardsp_free(d);
        // (the last 60 %, one stretch without a lock loss: the line count and the starts move together)
        const int i0 = nn * 4 / 10;
        for (int i = i0; i < nn; i++) { sx += xs[i]; sy += ys[i]; sxx += xs[i] * xs[i]; sxy += xs[i] * ys[i]; n++; }
        const double b1 = (n * sxy - sx * sy) / (n * sxx - sx * sx);
        ev_lcyc = b1 * 400.0 / 8.4;
        double rs = 0; for (int i = i0; i < nn; i++) { const double r = ys[i] - (sy / n + b1 * (xs[i] - sx / n)); rs += r * r; }
        fprintf(stderr, "event: line %.6f us (%.3f cycles), residual %.3f samples rms, %d lines, %s\n", ev_lcyc / 400.0, ev_lcyc, sqrt(rs / (n > 0 ? n : 1)), nn, s.pal ? "PAL" : "NTSC");
        if (!(b1 > 500 && b1 < 560) || sqrt(rs / n) > 2.0) { fprintf(stderr, "event: no clean line period in %s\n", argv[2]); return 1; }
    }
    // 2. a copy: the source frames within a whole number of video frames from the first
    const double span = (double)(uint32_t)(sfr[nsfr - 1].h[3] - sfr[0].h[3]);
    const int M = (int)floor(span / (ev_flines * ev_lcyc)); const double D = M * ev_flines * ev_lcyc;
    // (a frame covers its start .. end stamp: the next copy's first frame must begin after this copy's last one ends)
    const double f0len = (double)(uint32_t)(sfr[0].h[3] - sfr[0].h[4]);
    int ncp = 0; while (ncp < nsfr && (double)(uint32_t)(sfr[ncp].h[3] - sfr[0].h[3]) < D - f0len) ncp++;
    if (M < 1) { fprintf(stderr, "event: recording too short\n"); return 1; }
    const double cms = D / 400e3;                                      // a copy's length in ms
    // 3. the event stream: [0, total) ms; noise intervals; retunes
    double nz0 = -1, nz1 = -1, rt[2] = {-1, -1}, te = 0;
    if (!strcmp(kind, "cold")) te = 0;
    else if (!strcmp(kind, "retune")) { rt[0] = te = A1; }
    else if (!strcmp(kind, "drop")) { nz0 = A1; nz1 = te = A1 + A2; }
    else if (!strcmp(kind, "appear")) { nz0 = 0; nz1 = te = A1; }
    else if (!strcmp(kind, "chan")) { nz0 = rt[0] = A1; nz1 = rt[1] = te = A1 + A2; }
    else { fprintf(stderr, "event: unknown kind %s\n", kind); return 2; }
    const double total = te + tail;
    // the stream starts at a whole copy so that its first frame is a copy's first; (cold: the first copy as it is)
    const int ncopies = (int)ceil(total / cms) + 1;
    vfr_t *v = malloc(sizeof *v * (size_t)ncopies * ncp); int n = 0;
    for (int c = 0; c < ncopies; c++) for (int i = 0; i < ncp; i++) v[n++] = (vfr_t){i, c, 0};
    ev_build(v, n, D);
    int nend = nfr; for (int f = 0; f < nfr; f++) if (ev_ms(f) > total) { nend = f; break; }
    nfr = nend;
    // 4. the reference: the same frames, clean, decoded with the same history (cold: one copy more before them, so
    // that it is warm); fields by their frame in the event stream
    {
        const int lead = !strcmp(kind, "cold") ? ncp : 0, n = lead + nend; vfr_t *w = malloc(sizeof *w * (size_t)n);
        for (int i = 0; i < n; i++) w[i] = (vfr_t){i % ncp, i / ncp, 0};
        frm_t *keep = fr; const int nkeep = nfr;
        ev_build(w, n, D); free(w);
        ev_keep = 1; gd = ardsp_new(8.4e6, ev_field, NULL, NULL);
        static ardsp_smp_t sm[16384]; ardsp_tb3_t tb; memset(&tb, 0, sizeof tb);
        for (int f = 0; f < nfr; f++) {
            ev_src = f - lead;
            tb_from(&tb, fr[f].h); const int m = ardsp_frame_v3(gd, &tb, fr[f].ln, (int)fr[f].h[2], fr[f].h[3], sm, 16384); ardsp_push_block(gd, sm, m);
        }
        ardsp_free(gd); ev_keep = 0;
        for (int f = 0; f < nfr; f++) free(fr[f].ln);
        free(fr); fr = keep; nfr = nkeep;
    }
    carrier_power();
    const double pc = carrier_power();
    rng_s = 0x9E3779B97F4A7C15ull ^ (uint64_t)seed * 0xD1B54A32D192ED03ull; for (int i = 0; i < 10; i++) urand();
    if (cn < 900) add_noise(cn, 0);                                   // the signal's own C/N, everywhere
    for (int f = 0; f < nfr; f++) { const double t = ev_ms(f); v[f].noise = nz0 >= 0 && t >= nz0 && t < nz1; if (v[f].noise) ev_snow(f, pc); }
    // 5. decode (RXB_EVHLOG=FILE: its per-line log, ARDSP_HLOG's format)
    if (getenv("RXB_EVHLOG")) setenv("ARDSP_HLOG", getenv("RXB_EVHLOG"), 1);
    gd = ardsp_new(8.4e6, ev_field, NULL, NULL);
    unsetenv("ARDSP_HLOG");
    if (getenv("RX_STD")) ardsp_set_standard(gd, atoi(getenv("RX_STD")));
    if (getenv("RX_WEAK")) ardsp_set_weak_assist(gd, atoi(getenv("RX_WEAK")));
    if (getenv("RX_HOLD")) ardsp_set_fade_hold(gd, atoi(getenv("RX_HOLD")));
    static ardsp_smp_t sm[16384]; ardsp_tb3_t tb; memset(&tb, 0, sizeof tb);
    double t_lock = -1, t_solid = -1, t_vlock = -1, t_col = -1, t_st[4] = {-1, -1, -1, -1}, false_ms = 0, tprev = 0; int rti = 0, prev_lk = 0;
    long hl0 = -1;
    for (int f = 0; f < nfr; f++) {
        const double t = ev_ms(f); ev_t = t; ev_src = f;
        while (rti < 2 && rt[rti] >= 0 && t >= rt[rti]) { ardsp_retune(gd); rti++; }
        tb_from(&tb, fr[f].h); const int m = ardsp_frame_v3(gd, &tb, fr[f].ln, (int)fr[f].h[2], fr[f].h[3], sm, 16384); ardsp_push_block(gd, sm, m);
        ardsp_stats_t s; ardsp_stats(gd, &s);
        if (prev_lk && v[f].noise) false_ms += t - tprev;
        if (t >= te) {
            if (hl0 < 0) hl0 = (long)s.hlost;
            if (s.stage >= 0 && s.stage < 4 && t_st[s.stage] < 0) t_st[s.stage] = t - te;
            if (s.locked && t_lock < 0) t_lock = t - te;
            if (s.locked && s.solid && s.lev_ok && t_solid < 0) t_solid = t - te;
            if (s.locked && s.vlock && t_vlock < 0) t_vlock = t - te;
            ardsp_colour_t ci; ardsp_colour_info(gd, &ci);
            if (s.locked && ci.locked && t_col < 0) t_col = t - te;
        }
        prev_lk = s.locked; tprev = t;
    }
    ardsp_stats_t s; ardsp_stats(gd, &s);
    // steady picture: the median PSNR of the last 40 % of the fields after the event
    double t_field = -1, t_ok = -1, steady = -1; int nf = 0, f0 = -1;
    for (int k = 0; k < nevf; k++) if (evf[k].t >= te) { if (f0 < 0) f0 = k; nf++; }
    if (nf > 5) {
        double *ps = malloc(sizeof *ps * (size_t)nf); int np = 0;
        for (int k = f0 + nf * 6 / 10; k < nevf; k++) ps[np++] = evf[k].pic ? evf[k].psnr : -1;
        qsort(ps, (size_t)np, sizeof *ps, cmpd); steady = ps[np / 2]; free(ps);
        for (int k = f0; k < nevf; k++) {
            if (evf[k].pic && t_field < 0) t_field = evf[k].t - te;
            if (evf[k].pic && evf[k].psnr >= (steady - 4 < 20 ? steady - 4 : 20) && steady > 0 && t_ok < 0) t_ok = evf[k].t - te;
        }
    }
    if (getenv("RXB_FIELDS")) for (int k = 0; k < nevf; k++) fprintf(stderr, "field t %.1f (%+.1f) pic %d psnr %.1f\n", evf[k].t, evf[k].t - te, evf[k].pic, evf[k].psnr);
    printf("mode=event kind=%s a1=%.0f a2=%.0f cn=%.1f seed=%ld te=%.1f t_boot=%.1f t_settle=%.1f t_acq=%.1f t_lock=%.1f t_field=%.1f t_ok=%.1f t_solid=%.1f t_vlock=%.1f t_col=%.1f steady=%.2f false_ms=%.1f hlost=%ld copy_ms=%.1f\n",
           kind, A1, A2, cn, seed, te, t_st[0], t_st[1], t_st[2], t_lock, t_field, t_ok, t_solid, t_vlock, t_col, steady, false_ms, (long)s.hlost - hl0, cms);
    (void)ev_pic_n; (void)ev_tfield; (void)ev_tok_c; (void)ev_te;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: rxbench ref REC.bin OUT.ref [dev] | run|cold REC.bin REF.ref cn seed [dev] | runf NOISY.bin REF.ref [cn seed] | syn REC.bin OUT.bin cpu|dma|dma4 w|n cn seed [onset_ms] [dev] | dev REC.bin OUT.bin dev | noise REC.bin OUT.bin cn seed | shift REC.bin OUT.bin frame mhz\n");
        return 2;
    }
    const char *mode = argv[1];
    if (is_dma(argv[2])) load_dma(argv[2]); else load(argv[2]);
    if (!strcmp(mode, "event")) { if (ndfr) { fprintf(stderr, "rxbench event: AAR3 recordings only\n"); return 2; } return event_main(argc, argv); }
    if (!strcmp(mode, "syn")) {
        // syn REC.bin OUT.bin cpu|dma w|n cn seed [onset_ms] [dev]: the recording's picture through a sample path (above)
        if (argc < 8 || ndfr) { fprintf(stderr, "rxbench syn: REC.bin (AAR3) OUT.bin cpu|dma w|n cn seed [onset_ms] [dev]\n"); return 2; }
        const int d53 = !strcmp(argv[4], "dma53"), dma = !strcmp(argv[4], "dma") || !strcmp(argv[4], "dma4") || d53, dma4 = !strcmp(argv[4], "dma4") || d53, nar = argv[5][0] == 'n' && !dma4;
        const double cn = atof(argv[6]), on_ms = argc > 8 ? atof(argv[8]) : 0, dev = argc > 9 ? atof(argv[9]) : 1.0;
        rng_s = 0x9E3779B97F4A7C15ull ^ (uint64_t)atol(argv[7]) * 0xD1B54A32D192ED03ull; for (int i = 0; i < 10; i++) urand();
        if (on_ms > 0 && cn < 900) {                               // (noise only from on_ms into the stream: two native streams, spliced)
            syn_native(999, nar, dev);
            float *ci = nat_i, *cq = nat_q; const size_t len = nat_len; const double g = nat_gain;
            syn_native(cn, nar, dev);
            const double gn = nat_gain; nat_gain = g;              // (before the onset the clean stream at its gain)
            const int64_t cut = (int64_t)(((double)rd[0].t + on_ms * 400e3) * 7.0 / 125.0) - nat_n0;
            const float a = (float)(gn / g);                       // (after it: carrier + noise held at the clean power)
            for (size_t n = 0; n < len; n++) {
                if ((int64_t)n < cut) { nat_i[n] = ci[n]; nat_q[n] = cq[n]; } else { nat_i[n] *= a; nat_q[n] *= a; }
            }
            free(ci); free(cq);
        } else if (d53) {                                          // (two chains: two native streams, each with its own noise)
            syn_native(cn, 0, dev); float *ai = nat_i, *aq = nat_q; const double ga = nat_gain;
            syn_native(cn, 0, dev); nat_bi = nat_i; nat_bq = nat_q; nat_bgain = nat_gain; nat_i = ai; nat_q = aq; nat_gain = ga;
        } else {
            if (dma4 && getenv("RXB_NARROW_AT")) {
                syn_native(cn, 1, dev); nn_i = nat_i; nn_q = nat_q; nn_n0 = nat_n0; nn_len = nat_len; nn_gain = nat_gain; nn_have = 1;
                const int nh_ = nholes; int64_t (*h_)[2] = malloc((size_t)(nh_ ? nh_ : 1) * sizeof *h_); memcpy(h_, holes, (size_t)nh_ * sizeof *h_);
                for (const char *q = getenv("RXB_NARROW_AT"); q && *q && nsw_n < 64; ) {
                    const double tr = (double)rd[0].t + atof(q) * 400e3; int k_ = 0;
                    while (k_ < nh_ && ((double)h_[k_][0] < tr || h_[k_][1] - h_[k_][0] < 6000)) k_++;   // (a sweep hole: 15 us or more, not a dip of a few reads)
                    // (RXB_NARROW_NOSNAP=1: at the time asked, not at a sweep hole: a radio whose step restarts anywhere
                    // in the field, as DMA wide's at a weak signal)
                    nsw_t[nsw_n++] = k_ < nh_ && !getenv("RXB_NARROW_NOSNAP") ? (double)h_[k_][0] + 2 : tr;
                    fprintf(stderr, "rxbench syn: switch %d asked at %.1f ms, at the hole %.3f ms\n", nsw_n, atof(q), (nsw_t[nsw_n - 1] - (double)rd[0].t) / 400e3);
                    q = strchr(q, ','); if (q) q++;
                }
                free(h_);
            }
            syn_native(cn, nar, dev);
        }
        FILE *o = fopen(argv[3], "wb"); if (!o) { perror(argv[3]); return 1; }
        if (d53) syn_dma53(o); else if (dma4) syn_dma4(o); else if (dma) syn_dma(nar, o); else syn_cpu(nar, o);
        fclose(o); return 0;
    }
    if (!strcmp(mode, "shift")) {
        if (argc < 6) return 2;
        const int f_at = atoi(argv[4]); sh_mhz = atof(argv[5]);
        // the sweep holes: runs of 8+ receiver-off reads (|z| < 8); the shift starts after the first one from f_at
        read_times();
        size_t prev_end = 0, run = 0; int prev_f = -1, hole_f = -1;
        for (size_t i = 0; i < nrd; i++) {
            const int I = iq_i(rd[i].x), Q = iq_q(rd[i].x);
            if (I * I + Q * Q < 64) { run++; continue; }
            if (run >= 8) {
                int f = 0; while (f + 1 < nfr && fr_rd0[f + 1] <= i) f++;
                if (fr_rd0[f_at < nfr ? f_at : nfr - 1] <= i) { sh_from = i; hole_f = f; break; }
                prev_end = i; prev_f = f;
            }
            run = 0;
        }
        (void)prev_end;
        free(rd); rd = NULL; free(fr_ok); free(fr_rd0);
        if (sh_from == (size_t)-1) { fprintf(stderr, "rxbench shift: no hole after frame %d\n", f_at); return 1; }
        scale_dev(1.0);
        printf("shift %+.3f MHz from read %zu: hole in frame %d (the one before: frame %d)\n", sh_mhz, sh_from, hole_f, prev_f);
        FILE *o = fopen(argv[3], "wb"); if (!o) { perror(argv[3]); return 1; }
        for (int f = 0; f < nfr; f++) { fwrite(fr[f].h, 4, 8, o); fwrite(fr[f].ln, 32, fr[f].h[2], o); }
        fclose(o); return 0;
    }
    if (!strcmp(mode, "dev") || !strcmp(mode, "noise")) {
        if (mode[0] == 'd') scale_dev(atof(argv[4]));
        else {
            if (argc < 6) return 2;
            rng_s = 0x9E3779B97F4A7C15ull ^ (uint64_t)atol(argv[5]) * 0xD1B54A32D192ED03ull; for (int i = 0; i < 10; i++) urand();
            add_noise(atof(argv[4]), 0);
        }
        FILE *o = fopen(argv[3], "wb"); if (!o) { perror(argv[3]); return 1; }
        for (int f = 0; f < nfr; f++) { fwrite(fr[f].h, 4, 8, o); fwrite(fr[f].ln, 32, fr[f].h[2], o); }
        fclose(o); return 0;
    }
    if (!strcmp(mode, "ref")) {
        const double dev = argc > 4 ? atof(argv[4]) : 1.0;
        if (dev != 1.0) scale_dev(dev);
        keep_fields = 1;
        const dec_t r = decode();
        write_ref(argv[3], &r);
        ardsp_stats_t s; ardsp_stats(gd, &s);
        printf("ref fields=%d solid=%ld lines=%zu g=%.3f cn_est=%.1f pal=%d first_ms=%.1f\n", nfl, r.solid_fields, nli, s.gap_mhz, r.cn_est, s.pal, r.first_ms);
        return 0;
    }
    const int cold = !strcmp(mode, "cold"), file = !strcmp(mode, "runf");
    if ((strcmp(mode, "run") && !cold && !file) || argc < (file ? 4 : 6)) { fprintf(stderr, "rxbench: bad arguments\n"); return 2; }
    // runf NOISY.bin REF.ref [cn seed]: a recording that has its noise already (syn), scored as run from 100 ms after the
    // reference's first lock (syn's onset_ms must be at or before that: rxbench ref prints first_ms); cn, seed: labels
    const double cn = file ? (argc > 4 ? atof(argv[4]) : 999) : atof(argv[4]); const long seed = argc > 5 ? atol(argv[5]) : 0;
    const double dev = !file && argc > 6 ? atof(argv[6]) : 1.0;
    read_ref(argv[3]); find_glyphs();
    rng_s = 0x9E3779B97F4A7C15ull ^ (uint64_t)seed * 0xD1B54A32D192ED03ull; for (int i = 0; i < 10; i++) urand();
    if (dev != 1.0) scale_dev(dev);
    // run: warm start, the noise from 100 ms after the reference's first solid lock (a receiver that was locked
    // when the signal went weak); cold: the noise from the start (time to the first lock from cold)
    onset = 0;
    if (!cold) {
        uint64_t tc = 0; double t_first = -1;
        for (int f = 1; f < (ndfr ? ndfr : nfr) && ref_first >= 0; f++) {
            tc += ndfr ? (uint32_t)(dma_mc(f) - dma_mc(f - 1)) : (uint32_t)(fr[f].h[3] - fr[f - 1].h[3]);
            if (f == ref_first) t_first = tc / 400e3;
            if (t_first >= 0 && tc / 400e3 >= t_first + 100) { onset = f; break; }
        }
    }
    if (cn < 900 && !file) add_noise(cn, onset);
    const dec_t r = decode();
    // lines: each of the reference's solid lines is kept when this decode put a line within 2 grid samples (0.24 us,
    // ~3 pixels) of it with the same field line (the picture's line where it belongs, whatever the lock flag says);
    // "sync" when that line's sync edge was measured, too (of the reference's lines with a measured edge)
    qsort(li, nli, sizeof *li, cmp_ls);
    long nref = 0, nref_s = 0, kept = 0, sync = 0;
    for (size_t k = 0; k < nrl; k++) {
        if (!rl[k].solid || rl[k].fl < 0 || rl[k].fl > 330 || rl[k].frm < onset) continue;
        nref++; nref_s += rl[k].synced;
        size_t lo = 0, hi = nli;
        while (lo < hi) { const size_t md = (lo + hi) / 2; if (li[md].ls < rl[k].ls - 2.0) lo = md + 1; else hi = md; }
        for (size_t q = lo; q < nli && li[q].ls <= rl[k].ls + 2.0; q++)
            if (li[q].fl == rl[k].fl) { kept++; sync += li[q].synced && rl[k].synced; break; }
    }
    // sync edges: each picture line's measured edge against the line loop (ARDSP_HLOG), in ns: sd and a robust sd
    // (1.4826 x the median absolute value), synced lines of the solid stretch from the onset; and the line starts
    // against the reference's (the picture's horizontal jitter): sd in ns
    double esd = 0, emad = 0, lsd = 0; long nes = 0, nls = 0;
    {
        const double ns_ = 1e9 / (getenv("RXB_FS") ? atof(getenv("RXB_FS")) : 8.4e6);
        float *ab = malloc((nli + 1) * sizeof *ab); double s2 = 0;
        for (size_t k = 0; k < nli; k++) if (li[k].synced && li[k].solid && li[k].frm >= onset && li[k].fl >= 20) { s2 += (double)li_er[k] * li_er[k]; ab[nes++] = fabsf(li_er[k]); }
        if (nes) { qsort(ab, (size_t)nes, sizeof *ab, cmpf); esd = sqrt(s2 / nes) * ns_; emad = 1.4826 * ab[nes / 2] * ns_; }
        free(ab);
        double sd = 0, sm = 0; size_t q = 0;
        for (size_t k = 0; k < nrl; k++) {
            if (!rl[k].solid || rl[k].fl < 20 || rl[k].fl > 330 || rl[k].frm < onset) continue;
            while (q < nli && li[q].ls < rl[k].ls - 2.0) q++;
            for (size_t u = q; u < nli && li[u].ls <= rl[k].ls + 2.0; u++) if (li[u].fl == rl[k].fl) { const double e = li[u].ls - rl[k].ls; sm += e; sd += e * e; nls++; break; }
        }
        if (nls) { sm /= nls; lsd = sqrt(sd / nls - sm * sm > 0 ? sd / nls - sm * sm : 0) * ns_; }
    }
    long ref_solid = 0; for (int k = 0; k < nrf; k++) ref_solid += rf[k].solid != 0 && (int)rf[k].frm >= onset;
    const double mse = n_px ? se_y / n_px : 0;
    printf("mode=%s cn=%.1f seed=%ld dev=%.3f onset_ms=%.1f kept=%.4f sync=%.4f fields=%.4f losses=%d relocks=%d relock_ms=%.1f relock_max=%.1f censored=%d first_ms=%.1f psnr=%.3f mse=%.3f cmp=%ld glyphs=%ld glyph_bad=%ld nbox=%d cn_est=%.2f weak=%.1f hlost=%ld t=%.3f big=%.5f big_mse=%.4f clicks_w=%.3f clicks_b=%.3f esd=%.1f emad=%.1f lsd=%.1f\n",
           cold ? "cold" : file ? "file" : "warm", cn, seed, dev, r.onset_ms, nref ? (double)kept / nref : 0, nref_s ? (double)sync / nref_s : 0, ref_solid ? (double)r.solid_fields / ref_solid : 0,
           r.lossn, r.relock_n, r.relock_n ? r.relock_sum / r.relock_n : 0, r.relock_max, r.censored, r.first_ms,
           !ncmp ? -1.0 : mse > 0 ? 10 * log10(255.0 * 255 / mse) : 99, mse, ncmp, glyph_n, glyph_bad, nbx, r.cn_est, r.weak_pct, r.hlost, r.t_s, n_px ? n_big / n_px : 0, se_y > 0 ? se_big / se_y : 0,
           ncmp ? (double)n_click[0] / ncmp : 0, ncmp ? (double)n_click[1] / ncmp : 0, esd, emad, lsd);
    return 0;
}
