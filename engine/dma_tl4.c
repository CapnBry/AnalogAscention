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
#define COLDF 2                        // frames with every phase kept after a cold start

typedef struct { int64_t tt; int64_t j0; int32_t cost; int32_t node; int32_t par; int16_t L; int16_t ev; int16_t sh; } hyp_t;   // node -2: not made yet (parent par)
typedef struct { int64_t tt; int64_t j0; int32_t parent; int16_t L; int16_t ev; int16_t L2; } node_t;   // ev: the spacing before j0 (cycles; 0 cold)

static const int16_t SZ_CY[6] = {34, 38, 42, 50, 36, 32};
static const int16_t SZ_PR[6] = {0, 6 * QC, 6 * QC, 13 * QC / 2, 7 * QC, 7 * QC};
#define L28_PR (13 * QC / 2)
#define SHIFT_PR (5 * QC)

struct dtl4 {
    uint16_t x[RB]; int16_t a[RB], th[RB]; uint16_t gi[RB]; int8_t dc[RB];
    hyp_t *h, *h2; int nh;
    node_t *pool; int32_t pn;                      // next node (monotonic counter; index & (NPOOL-1))
    uint32_t mask[T];                              // bit i-1: step i of a group from phase s spans 2 native samples
    int64_t g0;                                    // global index of the frame's first read
    int64_t src0;                                  // absolute item index of ring read 0
    int64_t ej;                                    // next read to give out
    int coldn;                                     // frames left with every phase kept
    int64_t last_nat; int have;
    uint32_t next_first; int have_first;
    double dci, dcq, amp, sig;                     // running DC, mean amplitude, rotation noise (1/65536 turn)
    int warm;
    int M, Mb, dbg;
    dtl4_stats_t st;
};

dtl4_t *dtl4_new(void) {
    dtl4_t *t = calloc(1, sizeof *t); if (!t) return NULL;
    t->h = malloc(sizeof(hyp_t) * MAXH); t->h2 = malloc(sizeof(hyp_t) * MAXH); t->pool = malloc(sizeof(node_t) * NPOOL);
    for (int s = 0; s < T; s++) { uint32_t m = 0; int p = s; for (int i = 0; i < 32; i++) { if (p >= T - 43) m |= 1u << i; p = (p + 43) % T; } t->mask[s] = m; }
    const char *e = getenv("DTL4_M"); t->M = e ? atoi(e) : 0; e = getenv("DTL4_MB"); t->Mb = e ? atoi(e) : 0;
    e = getenv("DTL4_DBG"); t->dbg = e ? atoi(e) : 0;
    dtl4_reset(t); return t;
}
void dtl4_free(dtl4_t *t) { if (t) { free(t->h); free(t->h2); free(t->pool); free(t); } }
void dtl4_reset(dtl4_t *t) { t->nh = 0; t->have_first = 0; t->warm = 0; }
void dtl4_get_stats(const dtl4_t *t, dtl4_stats_t *s) { *s = t->st; s->sigma = t->sig / 65536.0; }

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
    uint32_t m = t->mask[s]; if (cnt < 32) m &= (1u << cnt) - 1; int sum = 0;
    while (m) { const int b = __builtin_ctz(m); m &= m - 1; sum += t->dc[(j0 + 1 + b) & RM]; }
    return sum;
}
static inline int32_t new_node(dtl4_t *t, int32_t parent, int64_t tt, int64_t j0, int L, int ev, int sh) {
    const int32_t id = t->pn++; node_t *n = &t->pool[id & (NPOOL - 1)];
    n->parent = parent; n->tt = tt; n->j0 = j0; n->L = (int16_t)L; n->ev = (int16_t)ev; n->L2 = (int16_t)sh; return id;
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
    static _Thread_local int32_t cmp[MAXH]; static _Thread_local int16_t slot[T * 4];
    hyp_t *src = t->h2; int32_t best = INT32_MAX;
    for (int i = 0; i < T * 4; i++) slot[i] = -1;
    for (int i = 0; i < n; i++) {
        const hyp_t *q = &src[i]; const int cnt = (int)(J - q->j0);
        const int c = q->cost + (cnt > 0 ? mask_sum(t, q->j0, cnt, phase_of(q->tt)) : 0);
        cmp[i] = c;
        // one per (phase at J, next event): the phase at J identifies the lattice path from here on
        const int pj = phase_of(q->tt + (int64_t)S24 * cnt); const int key = pj * 4 + (int)(((q->j0 + q->L) >> 1) & 3);
        const int o = slot[key];
        if (o < 0) slot[key] = (int16_t)i;
        else if (src[o].j0 + src[o].L != q->j0 + q->L) { if (c < cmp[o]) { cmp[o] = INT32_MAX; slot[key] = (int16_t)i; } else cmp[i] = INT32_MAX; }
        else if (c < cmp[o]) { cmp[o] = INT32_MAX; slot[key] = (int16_t)i; } else cmp[i] = INT32_MAX;
        if (cmp[i] < best) best = cmp[i];
    }
    // threshold, then the m best
    const int32_t lim = best + 16 * QC; int k = 0;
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

// the frame's evidence: rotation a, local rotation th (median of 7), weight gi, dc = c2 - c1
static void evidence(dtl4_t *t, const uint16_t *s, int n) {
    static _Thread_local float fr[4100], fi[4100], am[4100]; static _Thread_local int16_t an[4100 + 8];
    double si = 0, sq = 0;
    for (int i = 0; i < n; i++) { si += (int8_t)(s[i] & 0xff); sq += (int8_t)(s[i] >> 8); }
    si /= n; sq /= n;
    if (!t->warm) { t->dci = si; t->dcq = sq; } else { t->dci += 0.25 * (si - t->dci); t->dcq += 0.25 * (sq - t->dcq); }
    const float di = (float)t->dci, dq = (float)t->dcq;
    // the read before the frame (for the first rotation)
    const uint16_t xp = t->x[(t->g0 - 1) & RM];
    fr[0] = (float)(int8_t)(xp & 0xff) - di; fi[0] = (float)(int8_t)(xp >> 8) - dq;
    for (int i = 0; i < n; i++) { fr[i + 1] = (float)(int8_t)(s[i] & 0xff) - di; fi[i + 1] = (float)(int8_t)(s[i] >> 8) - dq; }
    double sa = 0;
    for (int i = 0; i <= n; i++) { am[i] = sqrtf(fr[i] * fr[i] + fi[i] * fi[i]); sa += am[i]; }
    sa /= (n + 1);
    if (!t->warm) t->amp = sa; else t->amp += 0.25 * (sa - t->amp);
    for (int i = 0; i < n; i++) {                        // angle of x[i] conj(x[i-1]) in 1/65536 turn
        const float re = fr[i + 1] * fr[i] + fi[i + 1] * fi[i], im = fi[i + 1] * fr[i] - fr[i + 1] * fi[i];
        const float ax = fabsf(re), ay = fabsf(im); const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
        const float q = mn / (mx + 1e-9f), q2 = q * q;
        float r = ((-0.0464964749f * q2 + 0.15931422f) * q2 - 0.327622764f) * q2 * q + q;   // atan(q), q in 0..1
        r = ay > ax ? 1.57079637f - r : r; r = re < 0 ? 3.14159274f - r : r; r = im < 0 ? -r : r;
        an[i + 3] = (int16_t)(int)(r * (32768.0f / 3.14159274f));
    }
    an[0] = an[1] = an[2] = an[3]; an[n + 3] = an[n + 4] = an[n + 5] = an[n + 2];
    const int g0 = (int)(t->g0 & RM);
    const float ginv = (float)(1048576.0 / (t->sig > 262 ? t->sig : 262)), ainv = (float)(1.0 / (t->amp + 1e-9));
    uint32_t hist[64]; memset(hist, 0, sizeof hist);
    for (int i = 0; i < n; i++) {
        // median of 7 (network on a copy)
        int16_t v0 = an[i], v1 = an[i + 1], v2 = an[i + 2], v3 = an[i + 3], v4 = an[i + 4], v5 = an[i + 5], v6 = an[i + 6];
#define SW(p, q) { const int16_t lo_ = p < q ? p : q, hi_ = p < q ? q : p; p = lo_; q = hi_; }
        SW(v0, v5) SW(v0, v3) SW(v1, v6) SW(v2, v4) SW(v0, v1) SW(v3, v5) SW(v2, v6) SW(v2, v3) SW(v3, v6) SW(v4, v5) SW(v1, v4) SW(v1, v3) SW(v3, v4)
#undef SW
        const int16_t th = v3, a = an[i + 3];
        const int d1 = abs((int16_t)(a - th)), d2 = abs((int16_t)(a - 2 * th));
        float w = (am[i] < am[i + 1] ? am[i] : am[i + 1]) * ainv; w = w < 0.05f ? 0.05f : w > 1.5f ? 1.5f : w;
        const uint32_t g = (uint32_t)(w * ginv);
        int r1 = (int)(((uint32_t)d1 * g) >> 16), r2 = (int)(((uint32_t)d2 * g) >> 16);
        r1 = r1 > CAPQ ? CAPQ : r1; r2 = r2 > CAPQ ? CAPQ : r2;
        const int j = (g0 + i) & RM;
        t->x[j] = s[i]; t->a[j] = a; t->th[j] = th; t->gi[j] = (uint16_t)g; t->dc[j] = (int8_t)((r2 * r2 - r1 * r1) >> 5);
        const int dm = (d1 < d2 ? d1 : d2) >> 7; hist[dm > 63 ? 63 : dm]++;
    }
    // the noise for the next frame: 1.4826 x the median of the distance to the nearer of k = 1, 2
    uint32_t acc = 0; int b = 0; for (; b < 63; b++) { acc += hist[b]; if (acc * 2 >= (uint32_t)n) break; }
    const uint32_t before = acc - hist[b]; const double med = (b + (hist[b] ? ((double)n / 2 - before) / hist[b] : 0.5)) * 128.0;
    const double sg = 1.4826 * med;
    if (!t->warm) t->sig = sg; else t->sig += 0.25 * (sg - t->sig);
    if (t->dbg > 2) { FILE *f = fopen("dtl4_ev.bin", "ab"); for (int i = 0; i < n; i++) { const int j = (g0 + i) & RM; int16_t r[4] = {t->a[j], t->th[j], (int16_t)t->gi[j], t->dc[j]}; fwrite(r, 2, 4, f); } fclose(f); }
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
            if (bc_) { const int gi_ = (nd->ev - 92) / 2; if (gi_ >= 0 && gi_ < 40) t->st.gaph[gi_]++; if (nd->L2) t->st.shifts++; }
            if (bc_) { if (nd->ev == 96) t->st.gap96++; else if (nd->ev >= 104 && nd->ev <= 114) t->st.gap104++; else t->st.gap_other++; }
            else for (int z = 0; z < 6; z++) if (nd->ev == SZ_CY[z]) t->st.size[z]++;
            if (nd->L == GL - 2) t->st.g28++;
        }
        for (int64_t j = ja; j < jn && m < DTL_MAXOUT; j++) {
            int64_t nat = nat_of(nd->tt + (int64_t)S24 * (j - nd->j0)); int conf = 255;
            if (j == nd->j0 && nd->L == GFIRST) conf = nd->ev ? 200 : 0;
            if (have && nat <= prev) { nat = prev + 1; if (conf > 64) conf = 64; t->st.back++; }
            const int64_t gp = have ? nat - prev - 1 : 0;
            o->x[m] = t->x[j & RM]; o->nat[m] = nat; o->gap[m] = (uint8_t)(gp > 255 ? 255 : gp); o->conf[m] = (uint8_t)conf;
            o->src[m] = t->src0 + j; m++;
            prev = nat; have = 1;
        }
    }
    if (jend > t->ej) t->ej = jend;
    t->last_nat = prev; t->have = have; o->n = m;
    return m;
}

int dtl4_push(dtl4_t *t, const dtl_in_t *in, dtl_out_t *o) {
    o->n = 0;
    const int n = (int)in->k;
    if (n < 64 || n > 4096 || (in->flags & 4)) return 0;
    int cold = t->nh == 0 || (in->flags & 8) || (t->have_first && in->first != t->next_first);
    int64_t skipped = 0;
    if (t->have_first && in->first != t->next_first) skipped = (int64_t)(uint32_t)(in->first - t->next_first);
    t->next_first = in->first + in->k; t->have_first = 1;
    if (!t->warm) { evidence(t, in->s, n); }             // first frame: the noise and DC from itself, then again
    evidence(t, in->s, n); t->warm = 1;
    const int64_t g0 = t->g0; hyp_t *H = t->h2; int nh = 0;
    // ---- read 0: the block change (or a cold start)
    if (cold) {
        t->st.resets++;
        // (time goes on by the reads lost at the mean spacing, so the native index stays near the truth)
        const int64_t base = (t->have ? (t->last_nat + 1) * T : 0) + (int64_t)((double)skipped * 24.353 * 7.0) + 8 * T;
        for (int s = 0; s < T; s++) { hyp_t *q = &H[nh++]; q->tt = base - base % T + s; q->j0 = g0; q->L = GFIRST; q->cost = 0; q->ev = 0; q->sh = 0; q->node = -2; q->par = -1; }
    } else {
        for (int i = 0; i < t->nh; i++) {
            const hyp_t *p = &t->h[i]; const int cnt = (int)(g0 - 1 - p->j0);
            const int c = p->cost + (cnt > 0 ? mask_sum(t, p->j0, cnt, phase_of(p->tt)) : 0);
            const int64_t tl = p->tt + (int64_t)S24 * cnt;
            for (int G = 92; G < 160 && nh < MAXH; G += 2) {
                hyp_t *q = &H[nh++]; q->tt = tl + 7 * G; q->j0 = g0; q->L = GFIRST; q->cost = c + gap_prior(G); q->ev = (int16_t)G; q->sh = 0;
                q->node = -2; q->par = p->node;
            }
            // off the 2-cycle lattice (the path's lattice is only as good as its start): a way back
            for (int u = -6; u <= 6 && nh < MAXH; u++) {
                if (!u) continue;
                hyp_t *q = &H[nh++]; q->tt = tl + 7 * 96 + u; q->j0 = g0; q->L = GFIRST; q->cost = c + SHIFT_PR; q->ev = 96; q->sh = (int16_t)u;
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
    int wide = 300;
    // ---- the long spacings
    const int64_t gend = g0 + n;
    for (;;) {
        int64_t J = INT64_MAX;
        for (int i = 0; i < nh; i++) { const int64_t e = t->h[i].j0 + t->h[i].L; if (e < J) J = e; }
        if (J >= gend) break;
        int n2 = 0; H = t->h2;
        for (int i = 0; i < nh; i++) {
            const hyp_t *p = &t->h[i];
            if (p->j0 + p->L != J) { H[n2++] = *p; continue; }
            const int cnt = p->L - 1; const int c = p->cost + mask_sum(t, p->j0, cnt, phase_of(p->tt));
            const int64_t tl = p->tt + (int64_t)S24 * cnt; const int64_t nl = nat_of(tl);
            for (int z = 0; z < 6 && n2 + 2 < MAXH; z++) {
                const int64_t tn = tl + 7 * SZ_CY[z]; const int k = (int)(nat_of(tn) - nl);
                const int cc = c + SZ_PR[z] + ev_cost(t, J, k > 6 ? 6 : k);
                hyp_t *q = &H[n2++]; q->tt = tn; q->j0 = J; q->L = GL; q->cost = cc; q->ev = SZ_CY[z]; q->sh = 0; q->node = -2; q->par = p->node;
                if (z == 0) { hyp_t *r = &H[n2++]; *r = *q; r->L = GL - 2; r->cost = cc + L28_PR; }
            }
        }
        wide -= GL;
        nh = prune(t, n2, all ? T : wide > 0 ? Mb : M, J);
    }
    t->nh = nh; t->g0 = gend; t->src0 = (int64_t)in->first - g0;
    if (cold) t->ej = g0;                                // (the reads held back from before the break are dropped)
    const int m = emit(t, gend - LAG, o);
    // costs back to a small range
    { int32_t mn = INT32_MAX; for (int i = 0; i < nh; i++) if (t->h[i].cost < mn) mn = t->h[i].cost; for (int i = 0; i < nh; i++) t->h[i].cost -= mn; }
    t->st.frames++; t->st.reads += (uint64_t)n;
    if (t->dbg > 1) fprintf(stderr, "dtl4: frame first %u n %d cold %d hyps %d sigma %.4f out %d\n", in->first, n, cold, nh, t->sig / 65536.0, m);
    return m;
}

int dtl4_flush(dtl4_t *t, dtl_out_t *o) { return emit(t, t->g0, o); }
