// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// DMA sample timeline, wide (code 4), for the zero-copy stream. See dma_tl4.h.
//
// Time is counted in 1/7 radio cycle: a native sample lasts 125, a read spacing of 24 cycles is 168 = 125 + 43.
// A hypothesis is the time of the first read of its group (the read after a long spacing or a block change), the
// group's length and a cost. Inside a group nothing is open: read i of the group is at tt + 168 i, and the step
// into it spans 2 native samples where the phase before it is >= 82, else 1. The cost of a group is therefore a
// sum of (c2 - c1) over a bit mask that depends only on the group's start phase; c1 is common to all hypotheses and
// left out. At a long spacing a hypothesis branches over its size (and a short next group), at a block change over
// the gap; the best few are kept. Each frame's reads are given out when the frame is done, along the best
// hypothesis' past.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif
#include "dma_tl4.h"

#define T DTL4_T
#define S24 168
#define RB 8192                        // ring of reads (two frames)
#define RM (RB - 1)
#define GL 30                          // reads between long spacings
#define GFIRST 32                      // the first group of a block
#define NPOOL 65536                    // history nodes (a ring)
#define MAXH 8192
#define QC 16                          // cost units per log unit
#define CAPQ 48                        // cost cap: 3 sigma (Q4)
#define LAG 64                         // reads held back at a frame's end (decided with the next frame)
#define LA 27                          // reads after an event that are weighed before its branches are cut
#define COLDF 2                        // frames with every phase kept after a cold start

typedef struct { int64_t tt; int64_t j0; int32_t cost; int32_t node; int32_t par; int32_t cj; int16_t L; int16_t ev; int16_t sh; } hyp_t;   // node -2: not made yet (parent par)
typedef struct { int64_t tt; int64_t j0; int32_t parent; int16_t L; int16_t ev; int16_t sh; } node_t;   // ev: the spacing before j0 (cycles; 0 cold)

#define NSZ 5
static const int16_t SZ_CY[6] = {34, 38, 42, 50, 36, 32};      // (36 and 32 are what the 100 MHz counter shows for 34: not real)
static const int16_t SZ_PR[6] = {0, 6 * QC, 6 * QC, 13 * QC / 2, 7 * QC, 7 * QC};
// the spacings tried at long spacing z: the usual one there (u0: 34, or 48 where the radio's CPU probes chain B), the
// rare 38 / 42 / 50, and the other of 34 / 48 (a probe that did not come, or one not announced)
static inline int sz_cy(int z, int u0) { return z == 0 ? u0 : z == 4 ? (u0 == 48 ? 34 : 48) : SZ_CY[z]; }
static inline int sz_pr(int z) { return z == 4 ? 13 * QC / 2 : SZ_PR[z]; }
#define RETRO_LIM (3 * QC)                                     // a 28 group is tried where it costs less than this more
#define L28_PR (13 * QC / 2)
#define SHIFT_PR (5 * QC)

struct dtl4 {
    uint16_t x[RB]; int16_t a[RB], th[RB]; uint16_t gi[RB]; int8_t dc[RB];
    int32_t ps[RB];                                // running sum of min(dc, 0): the least any path can cost over a stretch
    hyp_t *h, *h2; int nh;
    node_t *pool; int32_t pn;                      // next node (monotonic counter; index & (NPOOL-1))
    uint8_t mb[T][32], cb[33][32];                 // the same as bytes; the first cnt steps
    uint32_t mask[T];                              // bit i-1: step i of a group from phase s spans 2 native samples
    int64_t g0;                                    // global index of the frame's first read
    int64_t src0;                                  // absolute item index of ring read 0
    int64_t ej;                                    // next read to give out
    int prev_guard;                                // the frame before announced a guarded block change
    int coldn;                                     // frames left with every phase kept
    int64_t last_nat; int have;
    uint32_t next_first; int have_first;
    double sig;                                    // the rotation noise (1/65536 turn)
    dtl4_ev_t *ev; dtl4_evf_t *evf;                // the evidence stage of dtl4_push
    int M, Mb, dbg, thr, widen;
    dtl4_stats_t st;
};

dtl4_t *dtl4_new(void) {
    dtl4_t *t = calloc(1, sizeof *t); if (!t) return NULL;
    t->h = malloc(sizeof(hyp_t) * MAXH); t->h2 = malloc(sizeof(hyp_t) * MAXH); t->pool = malloc(sizeof(node_t) * NPOOL);
    t->ev = dtl4_ev_new(); t->evf = malloc(sizeof(dtl4_evf_t));
    for (int s = 0; s < T; s++) { uint32_t m = 0; int p = s; for (int i = 0; i < 32; i++) { if (p >= T - 43) m |= 1u << i; p = (p + 43) % T; } t->mask[s] = m; for (int i = 0; i < 32; i++) t->mb[s][i] = (m >> i) & 1 ? 0xff : 0; }
    for (int c = 0; c <= 32; c++) for (int i = 0; i < 32; i++) t->cb[c][i] = i < c ? 0xff : 0;
    const char *e = getenv("DTL4_M"); t->M = e ? atoi(e) : 0; e = getenv("DTL4_MB"); t->Mb = e ? atoi(e) : 0;
    e = getenv("DTL4_TH"); t->thr = e ? atoi(e) : 10 * QC; e = getenv("DTL4_WIDE"); t->widen = e ? atoi(e) : 0;
    e = getenv("DTL4_DBG"); t->dbg = e ? atoi(e) : 0;
    dtl4_reset(t); return t;
}
void dtl4_free(dtl4_t *t) { if (t) { free(t->h); free(t->h2); free(t->pool); free(t->ev); free(t->evf); free(t); } }
void dtl4_reset(dtl4_t *t) { t->nh = 0; t->have_first = 0; t->prev_guard = 0; dtl4_ev_reset(t->ev); }
void dtl4_get_stats(const dtl4_t *t, dtl4_stats_t *s) { *s = t->st; s->sigma = t->sig / 65536.0; }

static inline double cpu_ns(void) { struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts); return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec; }
static inline int phase_of(int64_t tt) { int p = (int)(tt % T); return p < 0 ? p + T : p; }
static inline int64_t nat_of(int64_t tt) { return tt >= 0 ? tt / T : -((-tt + T - 1) / T); }

// cost of read j spanning k native samples, less its cost at k = 1
static inline int ev_cost(const dtl4_t *t, int64_t j, int k) {
    const int i = (int)(j & RM); const int a = t->a[i], th = t->th[i]; const uint32_t g = t->gi[i];
    int d1 = abs((int16_t)(a - th)), dk = abs((int16_t)(a - k * th));
    int r1 = (int)(((uint32_t)d1 * g) >> 16), rk = (int)(((uint32_t)dk * g) >> 16);
    if (r1 > CAPQ) r1 = CAPQ;
    if (rk > CAPQ) rk = CAPQ;
    return (rk * rk - r1 * r1) >> 5;
}
// sum of dc over the 2-sample steps of reads j0+1 .. j0+cnt of a group whose first read j0 has phase s
static inline int mask_sum(const dtl4_t *t, int64_t j0, int cnt, int s) {
    const int i0 = (int)((j0 + 1) & RM);
    if (cnt <= 0) return 0;
    if (cnt > 32) cnt = 32;
    if (i0 + 32 <= RB) {                                 // (a plain loop: NEON)
        const int8_t *restrict d = t->dc + i0; const uint8_t *restrict mk = t->mb[s], *restrict cm = t->cb[cnt];
#ifdef __aarch64__
        const uint8x16_t m0 = vandq_u8(vld1q_u8(mk), vld1q_u8(cm)), m1 = vandq_u8(vld1q_u8(mk + 16), vld1q_u8(cm + 16));
        return vaddlvq_s8(vandq_s8(vld1q_s8(d), vreinterpretq_s8_u8(m0))) + vaddlvq_s8(vandq_s8(vld1q_s8(d + 16), vreinterpretq_s8_u8(m1)));
#else
        int sum = 0;
        for (int b = 0; b < 32; b++) sum += (int8_t)(d[b] & (int8_t)(mk[b] & cm[b]));
        return sum;
#endif
    }
    uint32_t m = t->mask[s]; if (cnt < 32) m &= (1u << cnt) - 1; int sum = 0;
    while (m) { const int b = __builtin_ctz(m); m &= m - 1; sum += t->dc[(j0 + 1 + b) & RM]; }
    return sum;
}
static inline int32_t new_node(dtl4_t *t, int32_t parent, int64_t tt, int64_t j0, int L, int ev, int sh) {
    const int32_t id = t->pn++; node_t *n = &t->pool[id & (NPOOL - 1)];
    n->parent = parent; n->tt = tt; n->j0 = j0; n->L = (int16_t)L; n->ev = (int16_t)ev; n->sh = (int16_t)sh; return id;
}
static inline int gap_prior(int G) {                   // measured on zn: 96 61 %, 106 19 %, 110 12 %, 112 5 %
    if (G == 96) return QC / 2;
    if (G == 106) return 17 * QC / 10;
    if (G == 110) return 22 * QC / 10;
    if (G == 112) return 3 * QC;
    if (G >= 100 && G <= 120) return 9 * QC / 2;
    if (G < 100) return 6 * QC;
    return 6 * QC + (G - 120) * QC / 20;
}

// keep the best m of h2[0..n) in h (one per phase and next event), costs taken up to read J (inclusive)
static int prune(dtl4_t *t, int n, int m, int64_t J) {
    static _Thread_local int32_t cmp[MAXH]; static _Thread_local int16_t slot[T * 4]; static _Thread_local int32_t key[MAXH];
    hyp_t *src = t->h2; int32_t best = INT32_MAX;
    // one per (phase at J, next event): the phase at J identifies the lattice path from here on
    for (int i = 0; i < n; i++) {
        const hyp_t *q = &src[i]; const int cnt = (int)(J - q->j0);
        cmp[i] = q->cj;
        key[i] = phase_of(q->tt + (int64_t)S24 * cnt) * 256 + (int)((q->j0 + q->L - J) & 255);
    }
    if (n <= 24) {                                       // few (a long spacing): compare all pairs
        for (int i = 1; i < n; i++) for (int o = 0; o < i; o++) if (key[o] == key[i] && cmp[o] != INT32_MAX) {
            if (cmp[i] < cmp[o]) cmp[o] = INT32_MAX; else { cmp[i] = INT32_MAX; break; }
        }
    } else {                                             // many (a block change): a table by phase
        for (int i = 0; i < T * 4; i++) slot[i] = -1;
        for (int i = 0; i < n; i++) {
            const int k4 = (key[i] >> 8) * 4 + ((key[i] >> 1) & 3); const int o = slot[k4];
            if (o < 0) slot[k4] = (int16_t)i;
            else if (cmp[i] < cmp[o]) { cmp[o] = INT32_MAX; slot[k4] = (int16_t)i; } else cmp[i] = INT32_MAX;
        }
    }
    for (int i = 0; i < n; i++) if (cmp[i] < best) best = cmp[i];
    // threshold, then the m best
    const int32_t lim = best + t->thr; int k = 0;
    for (int i = 0; i < n; i++) if (cmp[i] <= lim) { cmp[k] = cmp[i]; src[k] = src[i]; k++; }
    n = k;
    while (n > m) {                                      // drop the worst (n - m is small in the steady state)
        if (n > 4 * m) {                                 // many: a cut by value first (bisection on the cost range)
            int32_t lo = best, hi = lim;
            while (hi - lo > 1) { const int32_t mid = lo + (hi - lo) / 2; int c = 0; for (int i = 0; i < n; i++) c += cmp[i] <= mid; if (c >= m) hi = mid; else lo = mid; }
            k = 0; for (int i = 0; i < n; i++) if (cmp[i] <= hi) { cmp[k] = cmp[i]; src[k] = src[i]; k++; }
            if (k == n) { n = m; break; }
            n = k; continue;
        }
        int w = 0; for (int i = 1; i < n; i++) if (cmp[i] > cmp[w]) w = i;
        cmp[w] = cmp[n - 1]; src[w] = src[n - 1]; n--;
    }
    memcpy(t->h, src, sizeof(hyp_t) * (size_t)n);
    for (int i = 0; i < n; i++) { hyp_t *q = &t->h[i]; if (q->node == -2) q->node = new_node(t, q->par, q->tt, q->j0, q->L, q->ev, q->sh); }
    return n;
}

// the frame's evidence: rotation a, local rotation th (median of 7), weight gi, dc = c2 - c1.
// Written as plain passes over flat arrays so the compiler turns each into NEON.
#define EVN 4096
static inline int16_t mn16(int16_t a, int16_t b) { return a < b ? a : b; }
static inline int16_t mx16(int16_t a, int16_t b) { return a < b ? b : a; }
static void ev_angles(const float *restrict fr, const float *restrict fi, float *restrict am, int16_t *restrict an, int n) {
    // amplitude (a weight only): max + 3/8 min of |I|, |Q| (within 7 %)
    for (int i = 0; i <= n; i++) { const float x = fabsf(fr[i]), y = fabsf(fi[i]); am[i] = (x > y ? x : y) + 0.375f * (x > y ? y : x); }
    int i = 0;
#ifdef __aarch64__
    const float32x4_t c1 = vdupq_n_f32(-0.0464964749f), c2 = vdupq_n_f32(0.15931422f), c3 = vdupq_n_f32(-0.327622764f);
    const float32x4_t hpi = vdupq_n_f32(1.57079637f), pi = vdupq_n_f32(3.14159274f), sc = vdupq_n_f32(32768.0f / 3.14159274f), eps = vdupq_n_f32(1e-9f);
    for (; i + 8 <= n; i += 8) {                         // angle of x[i] conj(x[i-1]) in 1/65536 turn
        int32x4_t out[2];
        for (int h = 0; h < 2; h++) {
            const float32x4_t r0 = vld1q_f32(fr + i + 4 * h), r1 = vld1q_f32(fr + i + 4 * h + 1), i0 = vld1q_f32(fi + i + 4 * h), i1 = vld1q_f32(fi + i + 4 * h + 1);
            const float32x4_t re = vfmaq_f32(vmulq_f32(r1, r0), i1, i0), im = vfmsq_f32(vmulq_f32(i1, r0), r1, i0);
            const float32x4_t ax = vabsq_f32(re), ay = vabsq_f32(im), mx = vaddq_f32(vmaxq_f32(ax, ay), eps), mn = vminq_f32(ax, ay);
            float32x4_t rc = vrecpeq_f32(mx); rc = vmulq_f32(rc, vrecpsq_f32(mx, rc)); rc = vmulq_f32(rc, vrecpsq_f32(mx, rc));
            const float32x4_t q = vmulq_f32(mn, rc), q2 = vmulq_f32(q, q);
            float32x4_t r = vfmaq_f32(q, vmulq_f32(q2, q), vfmaq_f32(c3, q2, vfmaq_f32(c2, q2, c1)));
            r = vbslq_f32(vcgtq_f32(ay, ax), vsubq_f32(hpi, r), r);
            r = vbslq_f32(vcltzq_f32(re), vsubq_f32(pi, r), r);
            r = vbslq_f32(vcltzq_f32(im), vnegq_f32(r), r);
            out[h] = vcvtq_s32_f32(vmulq_f32(r, sc));
        }
        vst1q_s16(an + i, vcombine_s16(vmovn_s32(out[0]), vmovn_s32(out[1])));
    }
#endif
    for (; i < n; i++) {
        const float re = fr[i + 1] * fr[i] + fi[i + 1] * fi[i], im = fi[i + 1] * fr[i] - fr[i + 1] * fi[i];
        const float ax = fabsf(re), ay = fabsf(im); const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
        const float q = mn / (mx + 1e-9f), q2 = q * q;
        float r = ((-0.0464964749f * q2 + 0.15931422f) * q2 - 0.327622764f) * q2 * q + q;   // atan(q), q in 0..1
        r = ay > ax ? 1.57079637f - r : r; r = re < 0 ? 3.14159274f - r : r; r = im < 0 ? -r : r;
        an[i] = (int16_t)(int32_t)(r * (32768.0f / 3.14159274f));
    }
}
static void ev_median(const int16_t *restrict an, int16_t *restrict th, int n) {   // th[i] = median of an[i .. i+6]
    for (int i = 0; i < n; i++) {
        int16_t v0 = an[i], v1 = an[i + 1], v2 = an[i + 2], v3 = an[i + 3], v4 = an[i + 4], v5 = an[i + 5], v6 = an[i + 6], lo;
#define SW(p, q) lo = mn16(p, q); q = mx16(p, q); p = lo;
        SW(v0, v5) SW(v0, v3) SW(v1, v6) SW(v2, v4) SW(v0, v1) SW(v3, v5) SW(v2, v6) SW(v2, v3) SW(v3, v6) SW(v4, v5) SW(v1, v4) SW(v1, v3) SW(v3, v4)
#undef SW
        th[i] = v3;
    }
}
static void ev_costs(const int16_t *restrict a, const int16_t *restrict th, const float *restrict am, float ginv, float ainv,
                     uint16_t *restrict gi, int8_t *restrict dc, uint8_t *restrict dm, int n) {
    for (int i = 0; i < n; i++) {
        const int16_t e1 = (int16_t)(a[i] - th[i]), e2 = (int16_t)(a[i] - 2 * th[i]);
        const int32_t d1 = e1 < 0 ? -e1 : e1, d2 = e2 < 0 ? -e2 : e2;
        float w = (am[i] < am[i + 1] ? am[i] : am[i + 1]) * ainv; w = w < 0.05f ? 0.05f : w; w = w > 1.5f ? 1.5f : w;
        const int32_t g = (int32_t)(w * ginv);
        int32_t r1 = (int32_t)(((uint32_t)d1 * (uint32_t)g) >> 16), r2 = (int32_t)(((uint32_t)d2 * (uint32_t)g) >> 16);
        r1 = r1 > CAPQ ? CAPQ : r1; r2 = r2 > CAPQ ? CAPQ : r2;
        gi[i] = (uint16_t)g; dc[i] = (int8_t)((r2 * r2 - r1 * r1) >> 5);
        const int32_t m = (d1 < d2 ? d1 : d2) >> 7; dm[i] = (uint8_t)(m > 63 ? 63 : m);
    }
}
struct dtl4_ev { double dci, dcq, amp, sig; int warm; uint16_t xp; };   // running DC, mean amplitude, rotation noise (1/65536 turn), the read before
static void evidence(dtl4_ev_t *e, const uint16_t *s, int n, dtl4_evf_t *f) {
    static _Thread_local float fr[EVN + 8], fi[EVN + 8], am[EVN + 8];
    static _Thread_local int16_t an[EVN + 16]; static _Thread_local uint8_t dm[EVN + 8];
    int16_t *restrict th = f->th; uint16_t *restrict gi = f->gi; int8_t *restrict dc = f->dc;
    const uint8_t *restrict b = (const uint8_t *)s;
    int32_t si_ = 0, sq_ = 0;
    for (int i = 0; i < n; i++) { si_ += (int8_t)b[2 * i]; sq_ += (int8_t)b[2 * i + 1]; }
    const double si = (double)si_ / n, sq = (double)sq_ / n;
    if (!e->warm) { e->dci = si; e->dcq = sq; } else { e->dci += 0.25 * (si - e->dci); e->dcq += 0.25 * (sq - e->dcq); }
    const float di = (float)e->dci, dq = (float)e->dcq;
    const uint16_t xp = e->xp;                            // the read before the frame (for the first rotation)
    fr[0] = (float)(int8_t)(xp & 0xff) - di; fi[0] = (float)(int8_t)(xp >> 8) - dq;
    const float ginv = (float)(1048576.0 / (e->sig > 262 ? e->sig : 262)), ainv = (float)(1.0 / (e->amp + 1e-9));   // (the frame before's)
    uint32_t hist[64]; memset(hist, 0, sizeof hist);
    float sa_ = 0;
    // in pieces that stay in the first-level cache; the median and the costs run 3 reads behind the angles
    for (int s0 = 0; s0 < n; s0 += 512) {
        const int e0 = s0 + 512 < n ? s0 + 512 : n, c = e0 - s0;
        { float *restrict pr = fr + 1 + s0, *restrict pi = fi + 1 + s0; const uint8_t *restrict bb = b + 2 * s0;
          for (int i = 0; i < c; i++) { pr[i] = (float)(int8_t)bb[2 * i] - di; pi[i] = (float)(int8_t)bb[2 * i + 1] - dq; } }
        ev_angles(fr + s0, fi + s0, am + s0, an + 3 + s0, c);
        for (int i = s0; i < e0; i++) sa_ += am[i + 1];
        if (!s0) an[0] = an[1] = an[2] = an[3];
        if (e0 == n) an[n + 3] = an[n + 4] = an[n + 5] = an[n + 2];
        const int a0 = s0 ? s0 - 3 : 0, a1 = e0 == n ? n : e0 - 3;
        ev_median(an + a0, th + a0, a1 - a0);
        ev_costs(an + 3 + a0, th + a0, am + a0, ginv, ainv, gi + a0, dc + a0, dm + a0, a1 - a0);
        for (int i = a0; i < a1; i += 4) hist[dm[i]]++;
    }
    const double sa = (double)sa_ / n;
    if (!e->warm) e->amp = sa; else e->amp += 0.25 * (sa - e->amp);
    memcpy(f->x, s, 2 * (size_t)n); memcpy(f->a, an + 3, 2 * (size_t)n);
    // the noise for the next frame: 1.4826 x the median of the distance to the nearer of k = 1, 2 (every 4th read)
    const uint32_t nhh = (uint32_t)((n + 3) / 4);
    uint32_t acc = 0; int bb = 0; for (; bb < 63; bb++) { acc += hist[bb]; if (acc * 2 >= nhh) break; }
    const uint32_t before = acc - hist[bb]; const double med = (bb + (hist[bb] ? ((double)nhh / 2 - before) / hist[bb] : 0.5)) * 128.0;
    const double sg = 1.4826 * med;
    if (!e->warm) e->sig = sg; else e->sig += 0.25 * (sg - e->sig);
}
dtl4_ev_t *dtl4_ev_new(void) { return calloc(1, sizeof(dtl4_ev_t)); }
void dtl4_ev_free(dtl4_ev_t *e) { free(e); }
void dtl4_ev_reset(dtl4_ev_t *e) { memset(e, 0, sizeof *e); }
void dtl4_evidence(dtl4_ev_t *e, const dtl_in_t *in, dtl4_evf_t *f) {
    f->first = in->first; f->k = in->k; f->flags = in->flags; f->level = in->level; f->chain = in->chain; f->mode = in->mode; f->guard = in->guard;
    const int n = (int)in->k;
    if (n < 64 || n > EVN || (in->flags & 4)) { f->k = 0; return; }
    if (!e->warm) evidence(e, in->s, n, f);              // first frame: the noise and DC from itself, then again
    evidence(e, in->s, n, f); e->warm = 1; e->xp = in->s[n - 1]; f->sig = e->sig;
}

// the reads up to jend (not included) out, along the best hypothesis' past
static int emit(dtl4_t *t, int64_t jend, dtl_out_t *o) {
    const int64_t gend = t->g0; const int nh = t->nh; o->n = 0;
    if (!nh) return 0;
    // ---- the best hypothesis and its past: this frame's groups
    int bi = 0; int32_t bc = INT32_MAX;
    for (int i = 0; i < nh; i++) {
        const hyp_t *p = &t->h[i]; const int cnt = (int)(gend - 1 - p->j0);
        const int c = p->cost + (cnt > 0 ? mask_sum(t, p->j0, cnt, phase_of(p->tt)) : 0);
        if (c < bc) { bc = c; bi = i; }
    }
    static _Thread_local int32_t chain[1024]; int nc = 0;
    for (int32_t id = t->h[bi].node; id >= 0 && nc < 1024; ) {
        const node_t *nd = &t->pool[id & (NPOOL - 1)];
        if (t->pn - id >= NPOOL) break;
        chain[nc++] = id; if (nd->j0 <= t->ej) break;
        id = nd->parent;
    }
    int64_t prev = t->last_nat; int have = t->have; int m = 0;
    for (int ci = nc - 1; ci >= 0; ci--) {
        const node_t *nd = &t->pool[chain[ci] & (NPOOL - 1)];
        int64_t jn = ci > 0 ? t->pool[chain[ci - 1] & (NPOOL - 1)].j0 : gend;
        if (jn > jend) jn = jend;
        int64_t ja = nd->j0 > t->ej ? nd->j0 : t->ej;
        if (ci == nc - 1 && ja > t->ej) t->ej = ja;      // (history lost: skip)
        if (nd->ev && nd->j0 >= t->ej && nd->j0 < jend) {
            const int bc_ = nd->L == GFIRST;
            t->st.groups += !bc_;
            if (bc_) { const int gi_ = (nd->ev - 92) / 2; if (gi_ >= 0 && gi_ < 40) t->st.gaph[gi_]++; if (nd->sh) t->st.shifts++; }
            if (bc_) { if (nd->ev == 96) t->st.gap96++; else if (nd->ev >= 104 && nd->ev <= 114) t->st.gap104++; else t->st.gap_other++; }
            else { for (int z = 0; z < 4; z++) if (nd->ev == SZ_CY[z]) t->st.size[z]++; if (nd->ev == 48) t->st.size[4]++; }
            if (nd->sh == 28) t->st.g28++;
        }
        if (ja >= jn) continue;
        const int64_t tj = nd->tt + (int64_t)S24 * (ja - nd->j0); int64_t natj = nat_of(tj); int phj = (int)(tj - natj * T);
        if (m + (jn - ja) > DTL_MAXOUT) jn = ja + (DTL_MAXOUT - m);
        {   // the group's first read here: checked against the read before; the rest follow from the phase
            int64_t nat = natj; int conf = 255;
            if (ja == nd->j0 && nd->L == GFIRST) conf = nd->ev ? 200 : 0;
            if (have && nat <= prev) { natj = nat = prev + 1; if (conf > 64) conf = 64; t->st.back++; }
            const int64_t gp = have ? nat - prev - 1 : 0;
            o->x[m] = t->x[ja & RM]; o->nat[m] = nat; o->gap[m] = (uint8_t)(gp > 255 ? 255 : gp); o->conf[m] = (uint8_t)conf; o->src[m] = t->src0 + ja; m++;
            have = 1;
        }
        for (int64_t j = ja + 1; j < jn; j++) {
            const int two = phj >= T - 43; phj += two ? 43 - T : 43; natj += 1 + two;
            o->x[m] = t->x[j & RM]; o->nat[m] = natj; o->gap[m] = (uint8_t)two; o->conf[m] = 255; o->src[m] = t->src0 + j; m++;
        }
        prev = natj;
    }
    if (jend > t->ej) t->ej = jend;
    t->last_nat = prev; t->have = have; o->n = m;
    return m;
}

int dtl4_push(dtl4_t *t, const dtl_in_t *in, dtl_out_t *o) {
    const double c0 = cpu_ns();
    dtl4_evidence(t->ev, in, t->evf);
    t->st.ns_ev += cpu_ns() - c0;
    return dtl4_push_ev(t, t->evf, o);
}
int dtl4_push_ev(dtl4_t *t, const dtl4_evf_t *in, dtl_out_t *o) {
    o->n = 0;
    const int n = (int)in->k;
    if (n < 64 || n > EVN || (in->flags & 4)) return 0;
    // radio image zi (modes 41 / 43): the frame before says whether this block change was guarded (then it is 96
    // cycles) and, in mode 43, that this block's first four long spacings carry a chain-B probe (48 cycles)
    const int guarded = t->prev_guard && (in->mode == 41 || in->mode == 43), probes = guarded && in->mode == 43;
    t->prev_guard = (in->mode == 41 || in->mode == 43) && in->guard != 0xffff;
    int cold = t->nh == 0 || (in->flags & 8) || (t->have_first && in->first != t->next_first);
    int64_t skipped = 0;
    if (t->have_first && in->first != t->next_first) skipped = (int64_t)(uint32_t)(in->first - t->next_first);
    t->next_first = in->first + in->k; t->have_first = 1;
    const double c1 = cpu_ns();
    {   // the frame's evidence into the ring
        const int r0 = (int)(t->g0 & RM); const int n1 = n < RB - r0 ? n : RB - r0, n2 = n - n1;
        memcpy(t->x + r0, in->x, 2 * (size_t)n1); memcpy(t->a + r0, in->a, 2 * (size_t)n1); memcpy(t->th + r0, in->th, 2 * (size_t)n1);
        memcpy(t->gi + r0, in->gi, 2 * (size_t)n1); memcpy(t->dc + r0, in->dc, (size_t)n1);
        if (n2 > 0) { memcpy(t->x, in->x + n1, 2 * (size_t)n2); memcpy(t->a, in->a + n1, 2 * (size_t)n2); memcpy(t->th, in->th + n1, 2 * (size_t)n2);
                      memcpy(t->gi, in->gi + n1, 2 * (size_t)n2); memcpy(t->dc, in->dc + n1, (size_t)n2); }
        int32_t acc_ = t->ps[(t->g0 - 1) & RM]; for (int i = 0; i < n; i++) { acc_ += in->dc[i] < 0 ? in->dc[i] : 0; t->ps[(r0 + i) & RM] = acc_; }
        t->sig = in->sig;
    }
    const int64_t g0 = t->g0, gend = g0 + n; hyp_t *H = t->h2; int nh = 0;
    // ---- read 0: the block change (or a cold start)
    if (cold) {
        t->st.resets++;
        // (time goes on by the reads lost at the mean spacing, so the native index stays near the truth)
        const int64_t base = (t->have ? (t->last_nat + 1) * T : 0) + (int64_t)((double)skipped * 24.353 * 7.0) + 8 * T;
        for (int s = 0; s < T; s++) { hyp_t *q = &H[nh++]; q->tt = base - base % T + s; q->j0 = g0; q->L = GFIRST; q->cost = 0; q->cj = mask_sum(t, g0, LA, s); q->ev = 0; q->sh = 0; q->node = -2; q->par = -1; }
    } else {
        for (int i = 0; i < t->nh; i++) {
            const hyp_t *p = &t->h[i]; const int cnt = (int)(g0 - 1 - p->j0);
            const int c = p->cost + (cnt > 0 ? mask_sum(t, p->j0, cnt, phase_of(p->tt)) : 0);
            const int64_t tl = p->tt + (int64_t)S24 * cnt;
            for (int G = 92; G < 160 && nh < MAXH; G += 2) {
                hyp_t *q = &H[nh++]; q->tt = tl + 7 * G; q->j0 = g0; q->L = GFIRST; q->cost = c + gap_prior(G) + (guarded && G != 96 ? 6 * QC : 0); q->cj = q->cost + mask_sum(t, g0, LA, phase_of(q->tt)); q->ev = (int16_t)G; q->sh = 0;
                q->node = -2; q->par = p->node;
            }
            // off the 2-cycle lattice (the path's lattice is only as good as its start): a way back
            for (int u = -6; u <= 6 && nh < MAXH; u++) {
                if (!u) continue;
                hyp_t *q = &H[nh++]; q->tt = tl + 7 * 96 + u; q->j0 = g0; q->L = GFIRST; q->cost = c + SHIFT_PR; q->cj = q->cost + mask_sum(t, g0, LA, phase_of(q->tt)); q->ev = 96; q->sh = (int16_t)u;
                q->node = -2; q->par = p->node;
            }
        }
    }
    if (cold) t->coldn = COLDF;
    const int all = t->coldn > 0; if (all) t->coldn--;
    // the beam: wider in noise (rotation noise over 0.045 turn: under about 12 dB C/N), where 8 lose the path
    const int noisy = t->sig > 0.045 * 65536.0;
    const int M = t->M ? t->M : noisy ? 24 : 8, Mb = t->Mb ? t->Mb : noisy ? 96 : 48;
    nh = prune(t, nh, all ? T : Mb, g0);
    int wide = t->widen;
    // ---- the long spacings
    for (;;) {
        int64_t J = INT64_MAX;
        for (int i = 0; i < nh; i++) { const int64_t e = t->h[i].j0 + t->h[i].L; if (e < J) J = e; }
        if (J >= gend) break;
        int n2 = 0; H = t->h2;
        // every branch is weighed with the reads that follow it (LA of them, or to the frame's end), so a wrong
        // spacing is gone at once and never branches itself
        const int la = gend - 1 - J < LA ? (int)(gend - 1 - J) : LA;
        const int u0 = probes && J - g0 < 126 ? 48 : 34;   // (the block's first four long spacings carry the probes)
        if (nh == 1 && !noisy && !all) {                 // one hypothesis left and the usual spacing fits: no search
            hyp_t *p = &t->h[0]; const int cnt = p->L - 1; const int c = p->cost + mask_sum(t, p->j0, cnt, phase_of(p->tt));
            const int64_t tl = p->tt + (int64_t)S24 * cnt, tn = tl + 7 * u0; const int64_t nl = nat_of(tl);
            const int e0 = ev_cost(t, J, (int)(nat_of(tn) - nl)), look = mask_sum(t, J, la, phase_of(tn));
            if (e0 + look - (t->ps[(J + la) & RM] - t->ps[(J - 1) & RM]) <= 5 * QC) {
                const int64_t t2 = tl - 2 * S24, tr = t2 + 7 * u0;
                const int pa = phase_of(t2), pb = pa + 43 >= T ? pa + 43 - T : pa + 43, p2 = phase_of(tr), p3 = p2 + 43 >= T ? p2 + 43 - T : p2 + 43;
                const int n1 = pa >= T - 43 ? t->dc[(J - 2) & RM] : 0, n2_ = pb >= T - 43 ? t->dc[(J - 1) & RM] : 0;
                const int e2 = ev_cost(t, J - 2, (int)(nat_of(tr) - nat_of(t2))), r1 = p2 >= T - 43 ? t->dc[(J - 1) & RM] : 0, r2 = p3 >= T - 43 ? t->dc[J & RM] : 0;
                if (L28_PR + e2 + r1 + r2 - (n1 + n2_ + e0) >= RETRO_LIM) {
                    p->node = new_node(t, p->node, tn, J, GL, u0, 0);
                    p->tt = tn; p->j0 = J; p->L = GL; p->cost = 0; p->ev = (int16_t)u0; p->sh = 0; t->st.coast++;
                    (void)c; continue;
                }
            }
        }
        static _Thread_local int32_t pc[MAXH]; int32_t pbest = INT32_MAX;
        for (int i = 0; i < nh; i++) {                   // the cost through each group's last read
            const hyp_t *p = &t->h[i]; if (p->j0 + p->L != J) continue;
            pc[i] = p->cost + mask_sum(t, p->j0, p->L - 1, phase_of(p->tt)); if (pc[i] < pbest) pbest = pc[i];
        }
        // the rare spacings only for the hypotheses near the best (all of them in noise and after a start)
        const int32_t rare_lim = pbest + (noisy || all ? 16 : 6) * QC;
        for (int i = 0; i < nh; i++) {
            const hyp_t *p = &t->h[i]; const int ph = phase_of(p->tt);
            if (p->j0 + p->L != J) {
                // (its own long spacing comes before the others' reads end: weighed with its best spacing there)
                const int64_t e = J + la, nx = p->j0 + p->L; int cj;
                if (e < nx) cj = p->cost + mask_sum(t, p->j0, (int)(e - p->j0), ph);
                else {
                    const int64_t tl = p->tt + (int64_t)S24 * (p->L - 1); const int64_t nl = nat_of(tl); int bz = INT32_MAX;
                    for (int z = 0; z < NSZ; z++) {
                        const int64_t tn = tl + 7 * sz_cy(z, probes && nx - g0 < 126 ? 48 : 34); const int k = (int)(nat_of(tn) - nl);
                        const int cz = sz_pr(z) + ev_cost(t, nx, k > 6 ? 6 : k) + mask_sum(t, nx, (int)(e - nx), phase_of(tn));
                        if (cz < bz) bz = cz;
                    }
                    cj = p->cost + mask_sum(t, p->j0, p->L - 1, ph) + bz;
                }
                hyp_t *q = &H[n2++]; *q = *p; q->cj = cj; continue;
            }
            const int cnt = p->L - 1; const int c = pc[i];
            const int64_t tl = p->tt + (int64_t)S24 * cnt; const int64_t nl = nat_of(tl);
            int nz = 1;
            for (int z = 0; z < nz && n2 + 2 < MAXH; z++) {
                const int64_t tn = tl + 7 * sz_cy(z, u0); const int k = (int)(nat_of(tn) - nl);
                const int e0 = ev_cost(t, J, k > 6 ? 6 : k), look = mask_sum(t, J, la, phase_of(tn));
                const int cc = c + sz_pr(z) + e0;
                hyp_t *q = &H[n2++]; q->tt = tn; q->j0 = J; q->L = GL; q->cost = cc; q->cj = cc + look;
                q->ev = (int16_t)sz_cy(z, u0); q->sh = 0; q->node = -2; q->par = p->node;
                // the rare spacings: only from a hypothesis near the best, and only where the usual one does not
                // already fit the reads after it about as well as anything could (no path costs less than ps says)
                if (z == 0 && c <= rare_lim && (noisy || all || e0 + look - (t->ps[(J + la) & RM] - t->ps[(J - 1) & RM]) > 5 * QC)) nz = NSZ;
            }
            if (c <= rare_lim && n2 < MAXH) {            // the group was 2 reads shorter: its long spacing came at J - 2
                // (from read J on the two are the same: only reads J - 2 .. J tell)
                const int64_t t2 = p->tt + (int64_t)S24 * (cnt - 2), tn = t2 + 7 * u0; const int k2 = (int)(nat_of(tn) - nat_of(t2));
                const int pa = phase_of(t2), pb = pa + 43 >= T ? pa + 43 - T : pa + 43, p2 = phase_of(tn), p3 = p2 + 43 >= T ? p2 + 43 - T : p2 + 43;
                const int n1 = pa >= T - 43 ? t->dc[(J - 2) & RM] : 0, n2_ = pb >= T - 43 ? t->dc[(J - 1) & RM] : 0;
                const int e2 = ev_cost(t, J - 2, k2), r1 = p2 >= T - 43 ? t->dc[(J - 1) & RM] : 0, r2 = p3 >= T - 43 ? t->dc[J & RM] : 0;
                const int64_t tnn = tl + 7 * u0; const int en = ev_cost(t, J, (int)(nat_of(tnn) - nl));
                if (L28_PR + e2 + r1 + r2 - (n1 + n2_ + en) < RETRO_LIM) {
                    hyp_t *q = &H[n2++]; q->tt = tn; q->j0 = J - 2; q->L = GL;
                    q->cost = c - n1 - n2_ + L28_PR + e2;
                    q->cj = q->cost + mask_sum(t, J - 2, la + 2, p2);
                    q->ev = (int16_t)u0; q->sh = 28; q->node = -2; q->par = p->node;
                }
            }
        }
        wide -= GL;
        nh = prune(t, n2, all ? T : wide > 0 ? Mb : M, J);
    }
    if (t->dbg == 5) { fprintf(stderr, "end:"); for (int i = 0; i < nh; i++) fprintf(stderr, " [c %d ph %d nx %d ev %d sh %d]", t->h[i].cost, phase_of(t->h[i].tt + (int64_t)S24 * (gend - 1 - t->h[i].j0)), (int)(t->h[i].j0 + t->h[i].L - gend), t->h[i].ev, t->h[i].sh); fputc(10, stderr); }
    t->nh = nh; t->g0 = gend; t->src0 = (int64_t)in->first - g0;
    if (cold) t->ej = g0;                                // (the reads held back from before the break are dropped)
    const double c2 = cpu_ns();
    const int m = emit(t, gend - LAG, o);
    const double c3 = cpu_ns(); t->st.ns_beam += c2 - c1; t->st.ns_out += c3 - c2; t->st.hyps += (uint64_t)nh;
    // costs back to a small range
    { int32_t mn = INT32_MAX; for (int i = 0; i < nh; i++) if (t->h[i].cost < mn) mn = t->h[i].cost; for (int i = 0; i < nh; i++) t->h[i].cost -= mn; }
    t->st.frames++; t->st.reads += (uint64_t)n;
    if (t->dbg > 1) fprintf(stderr, "dtl4: frame first %u n %d cold %d hyps %d sigma %.4f out %d\n", in->first, n, cold, nh, t->sig / 65536.0, m);
    return m;
}

int dtl4_flush(dtl4_t *t, dtl_out_t *o) { return emit(t, t->g0, o); }
