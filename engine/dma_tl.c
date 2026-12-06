// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// DMA sample timeline, narrow codes (dma_tl.h; contract docs/DECODER_INTERFACE.md; measurements
// sessions/2026-12-04/dmadata/NOTES.md).
//
// What is known about the reads (dmaradio FINDINGS, dmadata NOTES):
//   - the tap holds each native sample 250/7 radio cycles (11.2 MS/s), exactly, on the radio clock;
//   - inside a DMA block the reads come every 24 cycles, 32 / 36 after reads 15, 30, 45, ... (24.66 a read on average),
//     drifting a few cycles under bus contention: every hold is read once or twice, so a value change is one native
//     sample on and an equal pair is the same native sample, except for real equal pairs (two native samples of the same
//     value: clipping, the carrier near the LO; 0.6-2 in 10^4 reads), seen here when three or more reads are equal;
//   - between two blocks (an LLI reload) the reads stop for a time that varies with the bus (owner's 1024-item image:
//     105 cycles median, 96-112 quartiles; s4094: 215, 201-228; tails of stalls to 300+): nothing in the values says
//     how many native samples passed.
// At each block start the count of native samples n from the last read of the block to the first of the next is chosen
// by three things together (log likelihoods added):
//   1. the gap prior: the reads' place inside their holds is fitted from the repeat pattern of the 32 reads on each side
//      (lab read model), so the gap in cycles of each n is known to a cycle or two: G(n) = n Th + psiF - psiL; its
//      likelihood is the learnt distribution of the gap (a histogram of confident decisions, started from the image's
//      typical value). This alone is right where the gap is within half a hold of its usual value.
//   2. the FM phase across the reload: a straight phase line (constant frequency) through the 4 or 8 distinct samples
//      on each side; the advance over n samples is n times the mean frequency (robust: the FM is wrong at edges).
//   3. the stamp (format level 2): the counter BB+0xe90 read by the DMA in the reload, against the count's own time of
//      the first read after it; a slow average of that difference keeps the count from wandering a sample off over many
//      blocks (the single stamp is too loose to place one reload: its spread against the reads is about a hold).
// The colour burst is not used (dark and black-and-white pictures, low C/N): the decoder may refine with it.
#include "dma_tl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define W 32                           // reads each side for the phase fit
#define HIST (W + 16)                  // processed reads kept in front (the windows before a block start)
#define PCAP (8192 + HIST + DTL_LAG + 64)
#define NN 12                          // n = 0 .. 11 native samples across a reload
#define GB 400                         // gap histogram: 2-cycle bins, 0 .. 800 cycles
#define NPH 36                         // read phase grid (about a cycle)
#define E90P 1703937.0                 // BB+0xe90 resets every this many ticks (4 radio cycles each)

struct dtl {
    int B, bc_n[4], bc_e[4], level;
    uint16_t pv[PCAP]; int64_t pi[PCAP]; int np, done;          // reads: values, absolute index; [0, done) processed
    int64_t H; int have, run, chain; int64_t s_next;             // last native index out; equal-run length
    float gh[GB]; double gw;                                     // gap histogram (weights), total
    uint32_t predL[NPH], predR[NPH]; int predB;                  // the lab model's repeat pattern per phase (bits)
    float tL0[NPH], tR0[NPH];                                    // place of the last / first read in its hold per phase
    // stamps: (item index, unwrapped e90 time in cycles), the anchor
    int64_t st_i[16]; double st_t[16]; int st_n; double e90_base; uint32_t e90_last; int e90_have;
    double an_m, an_v; int an_n;                                 // stamp - count: mean, variance (cycles), count
    int64_t pend_S[8]; int64_t pend_H[8]; float pend_psi[8]; int pend_n;   // decided reloads waiting for their stamp
    dtl_stats_t st;
};

dtl_t *dtl_new(void) { dtl_t *t = calloc(1, sizeof *t); if (t) dtl_reset(t); return t; }
void dtl_free(dtl_t *t) { free(t); }
static void gap_init(dtl_t *t, double mean, double sd, double w) {
    for (int b = 0; b < GB; b++) { const double x = (b + 0.5) * 2.0, z = (x - mean) / sd; t->gh[b] = (float)(w * exp(-0.5 * z * z) * 2.0 / (sd * 2.5066)); }
    t->gw = w;
}
void dtl_reset(dtl_t *t) {
    memset(t, 0, sizeof *t);
    gap_init(t, 110, 40, 8);
}
void dtl_get_stats(const dtl_t *t, dtl_stats_t *s) {
    *s = t->st; s->B = t->B;
    double m = 0, v = 0, w = 0;
    for (int b = 0; b < GB; b++) { const double x = (b + 0.5) * 2.0; m += t->gh[b] * x; v += t->gh[b] * x * x; w += t->gh[b]; }
    if (w > 0) { m /= w; s->gap_mean = m; s->gap_sd = sqrt(v / w - m * m > 0 ? v / w - m * m : 0); }
    s->st_sd = sqrt(t->an_v);
}

// the lab read model: read p of a block at 24 p + 10 h(p) cycles after its first
static double model_t(int p) { return 24.0 * p + 10.0 * (p >= 16 ? (p - 16) / 15 + 1 : 0); }
static void model_tables(dtl_t *t) {
    for (int g = 0; g < NPH; g++) {
        const double ph = g * DTL_TH / NPH;                     // the hold grid's phase against the window's own origin
        uint32_t mL = 0, mR = 0;
        // left: reads B-W .. B-1 (times relative to the last read); bit q: pair (q-1, q) on the same hold
        for (int q = 1; q < W; q++) {
            const double a = model_t(t->B - W + q - 1) - model_t(t->B - 1), b = model_t(t->B - W + q) - model_t(t->B - 1);
            if (floor((a - ph) / DTL_TH) == floor((b - ph) / DTL_TH)) mL |= 1u << q;
            const double c = model_t(q - 1), d = model_t(q);
            if (floor((c - ph) / DTL_TH) == floor((d - ph) / DTL_TH)) mR |= 1u << q;
        }
        t->predL[g] = mL; t->predR[g] = mR;
        double r = fmod(-ph, DTL_TH); if (r < 0) r += DTL_TH;   // (the read at time 0: its place in its hold)
        t->tL0[g] = t->tR0[g] = (float)r;
    }
    t->predB = t->B;
}
// the best phase for the observed repeat bits (circular middle of the best scores)
static float fit_phase(const uint32_t *pred, uint32_t obs, const float *pl) {
    int sc[NPH], best = -1;
    const uint32_t mask = 0xfffffffeu;
    for (int g = 0; g < NPH; g++) { sc[g] = __builtin_popcount(~(pred[g] ^ obs) & mask); if (sc[g] > best) best = sc[g]; }
    float cr = 0, ci = 0;
    for (int g = 0; g < NPH; g++) if (sc[g] == best) { const float a = 2 * (float)M_PI * pl[g] / (float)DTL_TH; cr += cosf(a); ci += sinf(a); }
    float p = atan2f(ci, cr) / (2 * (float)M_PI) * (float)DTL_TH; if (p < 0) p += (float)DTL_TH;
    return p;
}
static inline float ang(uint16_t x) { return atan2f((float)(int8_t)(x >> 8), (float)(int8_t)(x & 0xff)) * (1.0f / (2 * (float)M_PI)); }
static inline float wrapf(float x) { return x - floorf(x + 0.5f); }
// distinct samples' phases from read j away from the boundary (dir -1: j, j-1, ...; +1: j, j+1, ...), at most m
static int side(const dtl_t *t, int j, int dir, int lo, int hi, float *ph, int m) {
    int c = 0; uint16_t prev = 0; int havep = 0;
    for (int i = j; i >= lo && i < hi && c < m; i += dir) {
        if (havep && t->pv[i] == prev) continue;
        ph[c++] = ang(t->pv[i]); prev = t->pv[i]; havep = 1;
    }
    return c;
}
// a straight phase line through the first m of ph (index 0 at the boundary): value at 0, slope, residual
static void line(const float *ph, int m, float *a0, float *a1, float *rho) {
    float u[8]; u[0] = ph[0]; for (int i = 1; i < m; i++) u[i] = u[i - 1] + wrapf(ph[i] - ph[i - 1]);
    float sx = 0, sy = 0, sxx = 0, sxy = 0; for (int i = 0; i < m; i++) { sx += i; sy += u[i]; sxx += (float)(i * i); sxy += i * u[i]; }
    const float den = m * sxx - sx * sx; *a1 = (m * sxy - sx * sy) / den; *a0 = (sy - *a1 * sx) / m;
    float rs = 0; for (int i = 0; i < m; i++) { const float e = u[i] - *a0 - *a1 * i; rs += e * e; }
    *rho = sqrtf(rs / (float)(m - 2));
}
static void fm_ll(const dtl_t *t, int j, int lo, int hi, float *ll) {
    float pl[8], pr[8]; const int nl = side(t, j - 1, -1, lo, hi, pl, 8), nr = side(t, j, +1, lo, hi, pr, 8);
    for (int n = 0; n < NN; n++) ll[n] = 0;
    if (nl < 4 || nr < 4) return;
    float th[2], fq[2], vt[2], vf[2];
    for (int sd = 0; sd < 2; sd++) {
        const float *p = sd ? pr : pl; const int m = sd ? nr : nl; float best = 1e30f;
        for (int mm = 4; mm <= 8 && mm <= m; mm += 4) {
            float a0, a1, rho; line(p, mm, &a0, &a1, &rho); if (rho < 0.02f) rho = 0.02f;
            const float v_t = rho * rho * 4.0f / mm, v_f = rho * rho * 12.0f / (float)(mm * mm * mm), sc = v_t + 4 * v_f;
            if (sc < best) { best = sc; th[sd] = a0; fq[sd] = sd ? a1 : -a1; vt[sd] = v_t; vf[sd] = v_f; }
        }
    }
    const float d = wrapf(th[1] - th[0]), fm = 0.5f * (fq[0] + fq[1]);
    float mx = -1e30f;
    for (int n = 0; n < NN; n++) {
        const float s2 = vt[0] + vt[1] + 0.25f * n * n * (vf[0] + vf[1]) + 0.0625f * n * n * (fq[1] - fq[0]) * (fq[1] - fq[0]) + 8e-4f;
        const float r = wrapf(d - n * fm);
        ll[n] = -0.5f * r * r / s2 - 0.5f * logf(s2); if (ll[n] > mx) mx = ll[n];
    }
    // robust: a mixture with "the FM says nothing" (edges, chroma)
    float s = 0; for (int n = 0; n < NN; n++) s += expf(ll[n] - mx);
    for (int n = 0; n < NN; n++) ll[n] = logf(0.65f * expf(ll[n] - mx) / s + 0.35f / NN);
}
static float gap_ll(const dtl_t *t, float G) {
    int b = (int)(G * 0.5f); const float floor_ = 0.002f;
    const float p = b < 0 || b >= GB ? 0 : t->gh[b] / (float)t->gw;
    return logf(p + floor_ / GB);
}
static void gap_learn(dtl_t *t, float G, float w) {
    const float dec = 1.0f - 1.0f / 1024; for (int b = 0; b < GB; b++) t->gh[b] *= dec; t->gw *= dec;
    const int c = (int)(G * 0.5f);
    for (int d = -4; d <= 4; d++) { const int b = c + d; if (b < 0 || b >= GB) continue; const float k = w * expf(-0.5f * (float)(d * d) / 4.0f) / 5.013f; t->gh[b] += k; t->gw += k; }
}
static int stamp_find(const dtl_t *t, int64_t S, double *tau) {
    for (int q = 0; q < t->st_n; q++) if (t->st_i[q] == S) { *tau = t->st_t[q]; return 1; }
    return 0;
}
static void anchor_add(dtl_t *t, double r) {
    if (t->an_n < 4) { t->an_m = t->an_n ? t->an_m + (r - t->an_m) / (t->an_n + 1) : r; t->an_v = 900; t->an_n++; return; }
    const double e = r - t->an_m;
    if (fabs(e) > 6 * sqrt(t->an_v) + 20) return;                                  // (a stall: not the anchor)
    t->an_m += e / 64; t->an_v += (e * e - t->an_v) / 64; if (t->an_n < 1000000000) t->an_n++;
}

static void emit(dtl_out_t *o, uint16_t x, int64_t nat, int gap, int conf, int64_t src) {
    if (o->n >= DTL_MAXOUT) return;
    const int i = o->n++; o->x[i] = x; o->nat[i] = nat; o->gap[i] = (uint8_t)(gap < 0 ? 0 : gap > 255 ? 255 : gap); o->conf[i] = (uint8_t)conf; o->src[i] = src;
}
// (test: DTL_ORACLE=file of "item n" lines, the reloads' n from an offline ground truth, tools/dmagt; others decided)
static int64_t *orc_i; static int8_t *orc_n; static int orc_cnt = -1;
static int oracle(int64_t ix) {
    if (orc_cnt < 0) {
        orc_cnt = 0; const char *p = getenv("DTL_ORACLE"); FILE *f = p ? fopen(p, "r") : NULL;
        if (f) { long long a; int b, cap = 0; while (fscanf(f, "%lld %d", &a, &b) == 2) { if (orc_cnt == cap) { cap = cap ? 2 * cap : 4096; orc_i = realloc(orc_i, (size_t)cap * sizeof *orc_i); orc_n = realloc(orc_n, (size_t)cap); } orc_i[orc_cnt] = a; orc_n[orc_cnt++] = (int8_t)b; } fclose(f); }
    }
    int lo = 0, hi = orc_cnt - 1;
    while (lo <= hi) { const int m = (lo + hi) / 2; if (orc_i[m] == ix) return orc_n[m]; if (orc_i[m] < ix) lo = m + 1; else hi = m - 1; }
    return -1;
}
static int holds_of_run(int r) { return r <= 2 ? 1 : (int)(1.0 + (r - 1) * 0.6906 + 0.5); }

// process reads [done, end) of the pending buffer
static void process(dtl_t *t, int end, dtl_out_t *o, int final) {
    for (int i = t->done; i < end; i++) {
        const uint16_t x = t->pv[i]; const int64_t ix = t->pi[i];
        t->st.reads++;
        if (!t->have) { t->have = 1; t->run = 1; emit(o, x, t->H, 0, 0, ix); continue; }
        const int contig = i > 0 && t->pi[i - 1] == ix - 1;
        if (!contig) {                                                        // (lost reads: the count goes on by the reads' mean rate)
            const int64_t lost = i > 0 ? ix - t->pi[i - 1] - 1 : 0;
            const int64_t g = (int64_t)llround((double)(lost + 1) * 0.6906);
            t->H += g < 1 ? 1 : g; t->run = 1; t->st.restarts++; emit(o, x, t->H, (int)(g - 1), 0, ix); continue;
        }
        if (t->B && ix % t->B == 0) {                                         // ---- a block start: decide n
            t->st.blocks++;
            const int lo = i - W >= 0 ? i - W : 0, hi = t->np;
            float ll[NN]; for (int n = 0; n < NN; n++) ll[n] = 0;
            float psiL = 0, psiF = 0; int have_ph = i - W >= 0 && i + W <= hi;
            if (have_ph) {
                uint32_t oL = 0, oR = 0;
                for (int q = 1; q < W; q++) { oL |= (uint32_t)(t->pv[i - W + q] == t->pv[i - W + q - 1]) << q; oR |= (uint32_t)(t->pv[i + q] == t->pv[i + q - 1]) << q; }
                psiL = fit_phase(t->predL, oL, t->tL0); psiF = fit_phase(t->predR, oR, t->tR0);
            }
            float G[NN];
            for (int n = 0; n < NN; n++) { G[n] = (float)(n * DTL_TH) + psiF - psiL; if (have_ph) ll[n] += gap_ll(t, G[n]); else ll[n] += gap_ll(t, (float)(n * DTL_TH)); }
            { float f[NN]; fm_ll(t, i, lo, i + W <= hi ? i + W : hi, f); for (int n = 0; n < NN; n++) ll[n] += f[n]; }
            double tau = 0; int hs = 0;
            if (t->an_n >= 8 && stamp_find(t, ix, &tau)) {                    // (the stamp: the count's time of this read against it)
                hs = 1; const double sd = sqrt(t->an_v) + 4;
                for (int n = 0; n < NN; n++) { const double r = tau - ((double)(t->H + n) * DTL_TH + psiF) - t->an_m; ll[n] += (float)(-0.5 * r * r / (sd * sd)); }
            }
            int nb = 1; for (int n = 0; n < NN; n++) if (ll[n] > ll[nb]) nb = n;
            { const int on = oracle(ix); if (on >= 0 && on < NN) { ll[on] = ll[nb] + 20; nb = on; } }
            float m2 = -1e30f; for (int n = 0; n < NN; n++) if (n != nb && ll[n] > m2) m2 = ll[n];
            const float marg = ll[nb] - m2;
            t->st.dec[marg < 1 ? 0 : marg < 3 ? 1 : marg < 6 ? 2 : 3]++; t->st.nhist[nb]++;
            if (have_ph && marg > 2) gap_learn(t, G[nb], marg > 6 ? 1.0f : 0.5f);
            t->H += nb; t->run = 1;
            if (t->level >= 2) {                                              // (its stamp may come later: keep it for the anchor)
                if (hs) anchor_add(t, tau - ((double)t->H * DTL_TH + psiF));
                else if (t->pend_n < 8) { t->pend_S[t->pend_n] = ix; t->pend_H[t->pend_n] = t->H; t->pend_psi[t->pend_n] = psiF; t->pend_n++; }
            }
            const int conf = marg >= 12 ? 254 : (int)(marg * 21);
            emit(o, x, t->H, nb - 1, conf, ix); continue;
        }
        if (x != t->pv[i - 1]) { t->H++; t->run = 1; emit(o, x, t->H, 0, 255, ix); continue; }
        // an equal pair: the same native sample, unless the run is too long for one (three reads span 49 cycles)
        t->run++;
        if (holds_of_run(t->run) > holds_of_run(t->run - 1)) { t->H++; t->st.real_eq++; emit(o, x, t->H, 0, 128, ix); }
    }
    (void)final;
    t->done = end;
}

static void stamps_in(dtl_t *t, const dtl_in_t *in, int64_t s0) {
    if (in->level < 2 || !in->st_idx) return;
    // absolute item index of the stamp (same 32-bit count as `first`)
    int64_t S = (s0 & ~0xffffffffll) | in->st_idx; if (S > s0 + (1ll << 31)) S -= 1ll << 32; else if (S < s0 - (1ll << 31)) S += 1ll << 32;
    if (t->st_n && t->st_i[(t->st_n - 1) & 15] == S) return;
    for (int q = 0; q < 16 && q < t->st_n; q++) if (t->st_i[q] == S) return;
    if (t->e90_have && in->st_e90 < t->e90_last) t->e90_base += E90P;
    t->e90_last = in->st_e90; t->e90_have = 1;
    const double tau = 4.0 * (t->e90_base + in->st_e90);
    const int q = t->st_n < 16 ? t->st_n++ : 0;
    if (q == 0 && t->st_n == 16) { memmove(t->st_i, t->st_i + 1, 15 * sizeof *t->st_i); memmove(t->st_t, t->st_t + 1, 15 * sizeof *t->st_t); t->st_i[15] = S; t->st_t[15] = tau; }
    else { t->st_i[q] = S; t->st_t[q] = tau; }
    t->st.stamps++;
    for (int p = 0; p < t->pend_n; p++) if (t->pend_S[p] == S) {                // (a reload decided before its stamp came)
        anchor_add(t, tau - ((double)t->pend_H[p] * DTL_TH + t->pend_psi[p]));
        t->pend_S[p] = t->pend_S[--t->pend_n]; t->pend_H[p] = t->pend_H[t->pend_n]; t->pend_psi[p] = t->pend_psi[t->pend_n]; break;
    }
}

int dtl_push(dtl_t *t, const dtl_in_t *in, dtl_out_t *o) {
    o->n = 0;
    if (in->flags & 4) return 0;
    const int k = (int)in->k; if (k <= 0 || k > 8192) return 0;
    // the 64-bit item index (the count wraps at 2^32)
    int64_t s0 = in->first;
    if (t->np) { const int64_t last = t->pi[t->np - 1]; s0 = (last & ~0xffffffffll) | in->first; if (s0 < last - (1ll << 31)) s0 += 1ll << 32; }
    if (t->np && (in->chain != t->chain || (in->flags & 8) || s0 <= t->pi[t->np - 1])) {   // another chain, a restart: start afresh
        dtl_flush(t, o); const int64_t H = t->H; const dtl_stats_t st = t->st; float gh[GB]; memcpy(gh, t->gh, sizeof gh); const double gw = t->gw;
        dtl_reset(t); t->H = H + 1; t->st = st; memcpy(t->gh, gh, sizeof gh); t->gw = gw;
    }
    t->chain = in->chain; t->level = in->level;
    stamps_in(t, in, s0);
    // block size: from the stamp (a multiple of it) or from the reads (a block's first read never repeats the one before)
    if (!t->B) {
        static const int cand[4] = {1024, 4094, 4095, 4096};
        for (int c = 0; c < 4; c++) {
            const int B = cand[c]; const int r = (int)(s0 % B);
            for (int i = r ? B - r : 0; i < k; i += B) if (i > 0 && in->s[i] && in->s[i - 1]) { t->bc_n[c]++; t->bc_e[c] += in->s[i] == in->s[i - 1]; }
        }
        for (int c = 0; c < 4 && !t->B; c++) if (t->bc_n[c] >= 24 && t->bc_e[c] * 40 <= t->bc_n[c]) t->B = cand[c];
        if (t->B) {
            model_tables(t);
            // the gap's usual value for this kind of image: one reload (1024-item blocks; n4094) or a reload, the stamp
            // read and another (s4094 / s1024)
            gap_init(t, t->level >= 2 ? 215 : 105, t->level >= 2 ? 30 : 20, 8);
        }
    }
    // append, then process all but the last DTL_LAG reads
    if (t->np + k > PCAP) {                                                  // (keep HIST processed reads in front)
        const int keep = t->done > HIST ? t->done - HIST : 0;
        memmove(t->pv, t->pv + keep, (size_t)(t->np - keep) * sizeof *t->pv); memmove(t->pi, t->pi + keep, (size_t)(t->np - keep) * sizeof *t->pi);
        t->np -= keep; t->done -= keep;
    }
    if (t->np + k > PCAP) { dtl_flush(t, o); t->np = 0; t->done = 0; }
    memcpy(t->pv + t->np, in->s, (size_t)k * sizeof *t->pv);
    for (int i = 0; i < k; i++) t->pi[t->np + i] = s0 + i;
    t->np += k; t->s_next = s0 + k;
    if (!t->B) { process(t, t->np > DTL_LAG ? t->np - DTL_LAG : t->done, o, 0); }   // (no block known yet: no decisions)
    else process(t, t->np - DTL_LAG > t->done ? t->np - DTL_LAG : t->done, o, 0);
    t->st.samples += (uint64_t)o->n;
    return o->n;
}
int dtl_flush(dtl_t *t, dtl_out_t *o) {
    const int n0 = o->n; process(t, t->np, o, 1); t->st.samples += (uint64_t)(o->n - n0); return o->n;
}
