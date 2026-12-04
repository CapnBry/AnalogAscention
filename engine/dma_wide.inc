// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// ---------------------------------------------------------------- stage 1, DMA wide (filter code 4) on a sample timeline
// Included by frame_dma.inc (the plan and work there call it; nothing of the other paths changes). ARDSP_DMAW=1 selects
// it for the wide DMA stream (the old k vote stays the default until this one is proven); it needs a timeline of the
// reads (the code-4 layer, or the oracle below for tests). Design, measurements: sessions/2026-12-04/dma16/dec/NOTES.md.
//
// The tap at code 4 is a complex stream of exactly 22.4 MS/s (125/7 radio cycles a native sample) behind a +-8.85 MHz
// channel filter. The DMA reads it every 24 cycles (32-44 now and then), so consecutive reads are 1 or 2 native samples
// apart (3 rarely; 8-25 at a block reload); 72 % of the native samples are read. The timeline gives each read its native
// index (records: value, nat, conf; docs/DECODER_INTERFACE.md). Here, per frame:
//   1. each step between two records: its phase advance (atan, turns) and native samples k; the step's frequency on its
//      own alias 22.4 / k MHz, inside the window [wtop - 22.4 / k, wtop) under the sync tip, as v3 and the old DMA-W
//      place theirs (k = 1: 22.4 MHz wide, never wrong; k = 2: 11.2 MHz, the whole picture range at the owner's
//      deviation; k = 3: 7.47 MHz, too narrow, so placed at the alias nearest its neighbours' median); click repair
//      (v3's median rule) at low C/N; a step of 4 or more native samples (a reload) is not used;
//   2. the uniform 22.4 MS/s frequency: each native sample the frequency of the step it lies in (the phase between two
//      reads is a straight line, or with ARDSP_DMAW_CURV a parabola through the neighbouring steps' frequencies); short
//      stretches without a valid step (a reload's 8-25 samples, a click) bridged by a straight line between the
//      frequencies either side and marked filled in: the picture may use them, no measurement does (ok 0 at their
//      grid samples, ok bit 1 near them: the tracker keeps the field before's pixel where the two disagree);
//   3. the output grid (any rate: the tracker's; each grid sample at its fractional native position): luma by a
//      polyphase FIR on the native samples (the standard path's response, NTSC null on 3.58 MHz; PAL the same shape
//      stretched to its 4.43 MHz null), the tracking value a 357 ns box (as v3's three steps), chroma as v3 / DMA: the
//      high pass (native value less its 357 ns box) times the subcarrier on the native time axis, summed over 1 us,
//      with the coherence gate.
// Output: ardsp_smp_t on the grid, the tracker (stage 2) unchanged.
#define DMAW_NN 8192                                // native samples a frame (4032 reads + pre tail: ~5800), at most
#define DMAW_L 12                                   // luma FIR: taps -L+1 .. L around the native sample below the grid point
#define DMAW_NP 32                                  // its phases (1/32 native sample = 0.56 ns)
#define DMAW_FILL 40                                // longest stretch of native samples bridged
#define DMAW_CB 11                                  // chroma box: 2 DMAW_CB + 1 native samples (1.03 us)
struct dmaw_scratch {
    float I[DMA_MAXS], Q[DMA_MAXS], re[DMA_MAXS], im[DMA_MAXS], th[DMA_MAXS], f[DMA_MAXS];
    int32_t u[DMA_MAXS]; uint8_t k[DMA_MAXS], stv[DMA_MAXS];
    float g[DMAW_NN + 64], vtn[DMAW_NN + 64]; uint8_t gv[DMAW_NN + 64], gf[DMAW_NN + 64], hv[DMAW_NN + 64];
    float Sr[DMAW_NN + 64], Si[DMAW_NN + 64], Se[DMAW_NN + 64], Sw[DMAW_NN + 64], hr[DMAW_NN + 64]; uint8_t cv[DMAW_NN + 64]; int32_t nb[DMAW_NN + 64];
};
static int dmaw_on(void) { static int v = -1; if (v < 0) v = getenv("ARDSP_DMAW") && atoi(getenv("ARDSP_DMAW")) != 0; return v; }
static int dmaw_curv(void) { static int v = -1; if (v < 0) v = getenv("ARDSP_DMAW_CURV") ? atoi(getenv("ARDSP_DMAW_CURV")) : 0; return v; }

// ---- the luma filter: polyphase taps h[p][j], j = 0 .. 2L-1 for native samples i0 - L + 1 + j, the grid point at
// i0 + p / NP. The prototype is the target response T(f) (v3's five-tap filter a5, b5, c5 at 8.696 MS/s, its null on the
// subcarrier, to 0.95 of the null's mirror; then down to 0 by a raised cosine over 0.9 MHz; PAL: the same frequency axis
// x 4.434 / 3.580, except on a weak signal (v3's low-C/N taps: pal = 0 here)), as a continuous impulse response (the inverse transform on 2048 points to 11.2 MHz), a Hann window of
// +-L native samples, each phase scaled to 1 at DC. The per-native-sample value is the mean frequency over its 44.6 ns,
// so T is divided by that box's response.
struct dmaw_fir { float a5, b5, c5; int pal; float h[DMAW_NP][2 * DMAW_L]; };
static void dmaw_design(dmaw_fir_t *F) {
    const double fsr = 400.0 / V3_READ_CYC, sc = F->pal ? 4.43361875 / 3.579545 : 1.0, fnull = 3.579545;
    // (the v3 response is symmetric about fsr / 2 = 4.348; up to 4.0 as the old DMA design, then a taper to 4.9 MHz)
    const double fa = 4.0 * sc, fb = 4.9 * sc;
    enum { NFq = 2048 }; static double T[NFq + 1];
    for (int q = 0; q <= NFq; q++) {
        const double f = 11.2 * q / NFq, fx = f / sc, x = 2 * M_PI * fx / fsr;
        double t = F->c5 + 2 * F->b5 * cos(x) + 2 * F->a5 * cos(2 * x);
        if (f > fa) t *= f >= fb ? 0 : 0.5 * (1 + cos(M_PI * (f - fa) / (fb - fa)));
        const double bx = M_PI * f / 22.4; t /= f > 0 ? sin(bx) / bx : 1;
        T[q] = t;
    }
    (void)fnull;
    for (int p = 0; p < DMAW_NP; p++) {
        double s = 0, hh[2 * DMAW_L];
        for (int j = 0; j < 2 * DMAW_L; j++) {
            const double tn = (double)(j - DMAW_L + 1) - (double)p / DMAW_NP;      // (native samples from the grid point)
            double a = 0;
            for (int q = 0; q <= NFq; q++) a += (q == 0 || q == NFq ? 0.5 : 1.0) * T[q] * cos(2 * M_PI * (11.2 * q / NFq) * tn / 22.4);
            const double w = fabs(tn) < DMAW_L ? 0.5 * (1 + cos(M_PI * tn / DMAW_L)) : 0;
            hh[j] = a * w; s += hh[j];
        }
        for (int j = 0; j < 2 * DMAW_L; j++) F->h[p][j] = (float)(hh[j] / s);
    }
}
// (PAL's wide band (to 6.1 MHz) costs luma noise on a weak signal: FM noise grows with f^2; 0.5 dB of PSNR against the
// CPU path at 8 - 15 dB C/N. Below ARDSP_DMAW_PALCN (18 dB, estimated: the ripple) PAL takes NTSC's band, back from
// 2 dB more.)
static int dmaw_weak(const ardsp_t *d) {
    static double on = -1; static int w; if (on < 0) on = getenv("ARDSP_DMAW_PALCN") ? atof(getenv("ARDSP_DMAW_PALCN")) : 18;
    const double cn = d->ripple > 0.002f ? -20.0 * log10((double)d->ripple) - 3.0 : 0;
    if (!w && cn > 0 && cn < on) w = 1; else if (w && cn > on + 2) w = 0;
    return w;
}
static const dmaw_fir_t *dmaw_fir(float a5, float b5, float c5, int pal) {
    static dmaw_fir_t tab[4]; static int nt;
    for (int i = 0; i < nt; i++) if (tab[i].a5 == a5 && tab[i].b5 == b5 && tab[i].c5 == c5 && tab[i].pal == pal) return &tab[i];
    dmaw_fir_t *F = &tab[nt < 4 ? nt++ : 3];
    F->a5 = a5; F->b5 = b5; F->c5 = c5; F->pal = pal; dmaw_design(F);
    return F;
}

// ---- records: the timeline of this frame's reads (native index, confidence)
// ARDSP_DMAW_TRUTH=file (rxbench syn ... dma4 with RXB_TRUTH): the oracle, each read's native step from the synthetic
// stream's truth. ARDSP_DMAW_ERR="pw,pr[,seed]": errors put in as the code-4 timeline makes them: a read's index one off
// (isolated, the next ones right; conf 255) with probability pw a read; a reload's decision one off with probability pr,
// everything after it shifted by one native sample until the next reload, its conf low more often than a right one's
// (DECODER_INTERFACE.md's table, roughly).
typedef struct {
    FILE *tf; int64_t nat; int have; uint64_t rng; double pw, pr; int off;
    uint64_t nrel, nrel_bad, nidx_bad;
} dmaw_oracle_t;
static double dmaw_rand(uint64_t *s) { *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27; return (double)((*s * 2685821657736338717ull) >> 11) * (1.0 / 9007199254740992.0); }
static int dmaw_oracle(const ardsp_dmahdr_t *h, const uint16_t *s, int64_t s0, dtl_out_t *o) {
    static dmaw_oracle_t O; static int init;
    if (!init) {
        init = 1; O.tf = getenv("ARDSP_DMAW_TRUTH") ? fopen(getenv("ARDSP_DMAW_TRUTH"), "rb") : NULL;
        if (O.tf) setvbuf(O.tf, NULL, _IOFBF, 1 << 20);              // (whole megabytes: the scratch disks are network mounts)
        int seed = 1; if (getenv("ARDSP_DMAW_ERR")) sscanf(getenv("ARDSP_DMAW_ERR"), "%lf,%lf,%d", &O.pw, &O.pr, &seed);
        O.rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)seed * 0xD1B54A32D192ED03ull;
    }
    o->n = 0;
    if (!O.tf) return -1;
    const int k = (int)h->k;
    for (int i = 0; i < k && o->n < DTL_MAXOUT; i++) {
        const int c = fgetc(O.tf); if (c == EOF) break;
        uint8_t conf = 255;
        if (!O.have || c == 0) { O.have = 1; conf = 0; O.nat += 64; }
        else {
            O.nat += c;
            if (c >= 4) {                                              // (a reload: the decision)
                const int bad = dmaw_rand(&O.rng) < O.pr;
                O.off = bad ? (dmaw_rand(&O.rng) < 0.5 ? -1 : 1) : 0; O.nrel++; O.nrel_bad += (uint64_t)bad;
                const double u = dmaw_rand(&O.rng);
                conf = (uint8_t)(bad ? (u < 0.6 ? 1 + 62 * dmaw_rand(&O.rng) : 64 + 126 * dmaw_rand(&O.rng)) : (u < 0.85 ? 64 + 190 * dmaw_rand(&O.rng) : 1 + 62 * dmaw_rand(&O.rng)));   // (0 is a restart)
            }
        }
        o->x[o->n] = s[i]; o->nat[o->n] = O.nat + O.off; o->gap[o->n] = (uint8_t)(c > 1 ? (c - 1 > 255 ? 255 : c - 1) : 0); o->conf[o->n] = conf; o->src[o->n] = s0 + i;
        o->n++;
    }
    if (O.pw > 0)                                                      // (isolated index errors, where the order allows)
        for (int q = 1; q + 1 < o->n; q++) {
            if (o->conf[q] != 255 || o->conf[q + 1] != 255 || dmaw_rand(&O.rng) >= O.pw) continue;
            const int64_t a = o->nat[q - 1], b = o->nat[q + 1], x = o->nat[q], y = dmaw_rand(&O.rng) < 0.5 ? x - 1 : x + 1;
            const int64_t z = y > a && y < b ? y : (x - 1 > a ? x - 1 : x + 1 < b ? x + 1 : x);
            if (z != x) { o->nat[q] = z; O.nidx_bad++; }
        }
    static int dbg = -1, cnt; if (dbg < 0) dbg = getenv("ARDSP_DMADBG") ? atoi(getenv("ARDSP_DMADBG")) : 0;
    if (dbg && ++cnt % 500 == 0) fprintf(stderr, "dmaw oracle: reloads %llu (%llu wrong), index errors %llu\n", (unsigned long long)O.nrel, (unsigned long long)O.nrel_bad, (unsigned long long)O.nidx_bad);
    return o->n;
}

// ---- plan: the frame's records into buf / tt. tt: the native sample's time, t(nat) = W.t0 + (nat - W.nat0) W.Tn cycles,
// started from the frame stamps' read time. The native clock is the radio's, and the picture's time axis must not move
// with the stamps: they wander by +-2000 cycles over tens of frames (synthetic streams; following them at 1/256 a frame
// moved the picture by samples). But the read-time model and the native count also drift apart slowly (real zn clip:
// 1000 cycles in 550 frames, ~7 ppm), and the frame times, sweep holes and float times need the two near each other. So
// a slow type-2 loop on the native period (time constant ~4000 frames, critically damped): the drift is taken out as a
// rate change of 7 ppm (the tracker learns line lengths), the wander hardly reaches the picture (g1 = 1/16384: under
// 1 ns; 1/2048 put 8.7 ns of line jitter into the test pattern). The difference while the loop settles (up to ~15000
// cycles) goes to the sweep holes' times (pl->w4e). More than 100000 cycles apart (a timeline that lost count without
// saying so): a fresh start from the reads.
typedef struct { int have; int64_t nat0, nat_last; double t0, Tn, e; } dmaw_tb_t;
static int dmaw_records(const ardsp_dmahdr_t *h, const uint16_t *s, int64_t s0, dtl_out_t *o) {
    static int src = -1; static dtl4_t *t4;
    if (src < 0) src = getenv("ARDSP_DMAW_TRUTH") ? 1 : 0;
    if (src) return dmaw_oracle(h, s, s0, o);
    if (!t4) t4 = dtl4_new();
    if (!t4) return -1;
    const dtl_in_t in = {.first = h->first, .k = h->k, .s = s, .level = h->level, .chain = h->chain, .flags = h->flags, .st_idx = h->st_idx,
                         .st_e90 = h->st_e90, .mode = h->mode, .guard = 0xffff};   // (guard: level 3's u16 at byte 66; not in the header struct yet)
    return dtl4_push(t4, &in, o);
}
static int dmaw_plan_samples(ardsp_tbd_t *tb, const ardsp_dmahdr_t *h, const uint16_t *s, int64_t s0, int64_t t0, double T,
                             uint16_t *buf, float *tt, int n0, int cap, ardsp_dplan_t *pl) {
    static dtl_out_t o; static dmaw_tb_t W;
    static int edbg = -1, ecnt; if (edbg < 0) edbg = getenv("ARDSP_DMAW_EDBG") != NULL;
    if (dmaw_records(h, s, s0, &o) < 0) return -1;                     // (no timeline: the caller takes the old path)
    pl->nrl = 0; pl->Tn = W.have ? (float)W.Tn : V3_NATIVE_CYC;
    if (o.n == 0) return n0;
    const double rd = tb->A - (double)tb->S * T;                       // (read r at about rd + r T)
    int n = n0;
    for (int q = 0; q < o.n && n < cap; q++) {
        if (!W.have || o.conf[q] == 0 || o.nat[q] <= W.nat_last || o.nat[q] - W.nat_last > 4096) {
            // (a fresh start, after lost frames or a restart: the mapping from the reads' own time; the grid fills between)
            if (edbg) fprintf(stderr, "dmaw restart: have %d conf %d nat %lld last %lld q %d\n", W.have, o.conf[q], (long long)o.nat[q], (long long)W.nat_last, q);
            W.nat0 = o.nat[q]; W.t0 = rd + (double)o.src[q] * T; W.Tn = V3_NATIVE_CYC; W.have = 1; W.e = 0;
            n = 0; pl->npre = 0; pl->nrl = 0;
        } else if (o.nat[q] - W.nat_last > 3 && n > 0 && pl->nrl < 16) { pl->rl_i[pl->nrl] = (int16_t)n; pl->rl_conf[pl->nrl] = o.conf[q]; pl->nrl++; }
        buf[n] = o.x[q]; tt[n] = (float)(W.t0 + (double)(o.nat[q] - W.nat0) * W.Tn - (double)t0); n++;
        W.nat_last = o.nat[q];
    }
    pl->Tn = (float)W.Tn;
    {
        double e = 0; int c = 0; for (int q = 0; q < o.n; q += 64) { e += rd + (double)o.src[q] * T - (W.t0 + (double)(o.nat[q] - W.nat0) * W.Tn); c++; }
        if (c) {
            e /= c; W.e = e;
            // (re-base at the last record, so that a new period applies from here on and nothing before moves)
            W.t0 += (double)(W.nat_last - W.nat0) * W.Tn; W.nat0 = W.nat_last;
            if (fabs(e) > 100000.0) { W.t0 += e; W.Tn = V3_NATIVE_CYC; e = 0; }
            else {
                static double g1 = -1; if (g1 < 0) g1 = getenv("ARDSP_DMAW_TG") ? 1.0 / atof(getenv("ARDSP_DMAW_TG")) : 1.0 / 16384;
                const double span = (double)(o.nat[o.n - 1] - o.nat[0]) + 1.0;
                W.t0 += g1 * e; W.Tn += 0.25 * g1 * g1 * e / span;
                if (W.Tn < 0.999 * V3_NATIVE_CYC) W.Tn = 0.999 * V3_NATIVE_CYC;
                if (W.Tn > 1.001 * V3_NATIVE_CYC) W.Tn = 1.001 * V3_NATIVE_CYC;
            }
        }
        pl->w4e = e;
        if (edbg) fprintf(stderr, "dmaw e %d %.1f Tn %.7f n %d nat %lld\n", ecnt++, c ? e : 0.0, W.Tn, o.n, (long long)o.nat[0]);
    }
    return n;
}

// ---- work
static int dmaw_work(struct ardsp_dscratch *sc0, const ardsp_dplan_t *pl, const uint16_t *buf, const float *tt, ardsp_smp_t *restrict out) {
    static const ardsp_smp_t none = {0, 0, 0, 0, 0, 0, 0};
    const int n = pl->n, M = pl->m_pre + pl->m_main;
    for (int m = 0; m < pl->m_pre; m++) out[m] = none;
    if (pl->hold || n < 16) { for (int m = pl->m_pre; m < M; m++) out[m] = none; return M; }
    if (!sc0->w) sc0->w = calloc(1, sizeof(struct dmaw_scratch));
    struct dmaw_scratch *sc = sc0->w; if (!sc) return 0;
    DPROF0();
    const float Tn = pl->Tn, iTn = 1.0f / pl->Tn;                       // (the native period on the frame stamps' clock: dmaw_plan_samples)
    const float dI = pl->dI, dQ = pl->dQ, qa = pl->qa, qb = pl->qb;
    // ---- 1. records: samples, phase advance of each step, native samples of each step
    float *restrict I = sc->I, *restrict Q = sc->Q, *restrict a2 = sc0->a2;
    for (int i = 0; i < n; i++) {
        const uint16_t x = buf[i];
        const float Ii = (float)(int8_t)(x & 0xff) - dI, Q0 = (float)(int8_t)(x >> 8) - dQ, Qi = Q0 + qa * Q0 + qb * Ii;
        I[i] = Ii; Q[i] = Qi; a2[i] = Ii * Ii + Qi * Qi;
    }
    {
        float *restrict re = sc->re, *restrict im = sc->im;
        for (int i = 1; i < n; i++) { re[i] = Q[i] * Q[i - 1] + I[i] * I[i - 1]; im[i] = Q[i] * I[i - 1] - I[i] * Q[i - 1]; }
        dma_angles(im + 1, re + 1, sc->th + 1, n - 1); sc->th[0] = 0;
    }
    int32_t *restrict u = sc->u; uint8_t *restrict kk = sc->k;
    { const float t0_ = tt[0]; for (int i = 0; i < n; i++) u[i] = (int32_t)lrintf((tt[i] - t0_) * iTn); }
    kk[0] = 0; for (int i = 1; i < n; i++) { const int32_t d = u[i] - u[i - 1]; kk[i] = (uint8_t)(d < 0 ? 0 : d > 255 ? 255 : d); }
    const int NU = u[n - 1] + 1;
    if (NU > DMAW_NN) return 0;
    DPROF(1, "w4 samples+angles");
    {   // receiver's off time (as v3): rates in records
        const float rate = 400.0f / pl->T;
        dma_valid(sc0, n, pl->a2rec, (int)lrintf(0.69f * rate), (int)lrintf(1.84f * rate), (int)lrintf(0.92f * rate));
    }
    // ---- 2. step frequencies on their own alias inside the window
    float *restrict f = sc->f; uint8_t *restrict stv = sc->stv; const uint8_t *restrict v = sc0->v;
    const float wtop = pl->wtop;
    stv[0] = 0; f[0] = 0;
    for (int i = 1; i < n; i++) {
        const int k = kk[i]; const float P = k >= 1 && k <= 3 ? 22.4f / (float)k : 1.0f;
        float x = sc->th[i] * P;
        x -= P * floorf((x - (wtop - P)) / P);
        f[i] = x; stv[i] = (uint8_t)(v[i] & v[i - 1] & (k >= 1) & (k <= 3));
    }
    DPROF(3, "w4 freq");
    // ---- click repair (v3's median rule, ARDSP_CR=3) at low C/N; the k = 3 steps always
    {
        const int all = pl->lowcn && pl->cr >= 3; const float big = v3_cr_big, near = v3_cr_near;
        for (int q = 1; q < n; q++) {
            if (!stv[q] || (!all && kk[q] != 3)) continue;
            float vb[4]; int nv = 0;
            for (int d = -2; d <= 2; d++) { const int j = q + d; if (d && j >= 1 && j < n && stv[j]) vb[nv++] = f[j]; }
            if (nv < 2) { if (kk[q] == 3) stv[q] = 0; continue; }
            for (int a_ = 1; a_ < nv; a_++) { const float t = vb[a_]; int b_ = a_ - 1; while (b_ >= 0 && vb[b_] > t) { vb[b_ + 1] = vb[b_]; b_--; } vb[b_ + 1] = t; }
            const float pr = nv & 1 ? vb[nv >> 1] : 0.5f * (vb[(nv >> 1) - 1] + vb[nv >> 1]);
            const float P = 22.4f / (float)kk[q], x = f[q], dv_ = x - pr;
            if (kk[q] != 3 && fabsf(dv_) <= big * P) continue;
            const float alt = x - P * floorf(dv_ / P + 0.5f);
            if (kk[q] == 3 || fabsf(alt - pr) < near * P) f[q] = alt;
        }
    }
    DPROF(4, "w4 click");
    // ---- 3. the uniform 22.4 MS/s frequency (native sample j: the mean over (j - 1, j])
    float *restrict g = sc->g; uint8_t *restrict gv = sc->gv, *restrict gf = sc->gf;
    memset(gv, 0, (size_t)NU + 64); memset(gf, 0, (size_t)NU + 64);
    const int curv = dmaw_curv();
    for (int i = 1; i < n; i++) {
        if (!stv[i]) continue;
        const int k = kk[i], a = u[i - 1] + 1;
        if (k == 1) { g[a] = f[i]; gv[a] = 1; continue; }
        if (k == 2 && curv && stv[i - 1] && i + 1 < n && stv[i + 1]) {
            // (the frequency as a straight line through the steps around: slope from the neighbours' centres)
            const float cp = 0.5f * (float)(u[i - 2 >= 0 ? i - 2 : 0] + u[i - 1]), cn = 0.5f * (float)(u[i] + u[i + 1]);
            const float sl = (f[i + 1] - f[i - 1]) / (cn - cp);
            g[a] = f[i] - 0.5f * sl; g[a + 1] = f[i] + 0.5f * sl; gv[a] = gv[a + 1] = 1; continue;
        }
        for (int j = 0; j < k; j++) { g[a + j] = f[i]; gv[a + j] = 1; }
    }
    // (short stretches without a valid step: a straight line between the values either side, marked filled in)
    for (int j = 1; j < NU; ) {
        if (gv[j] || !gv[j - 1]) { j++; continue; }
        int e = j; while (e < NU && !gv[e]) e++;
        if (e < NU && e - j <= DMAW_FILL) {
            const float ga = g[j - 1], gb = g[e], st = (gb - ga) / (float)(e - j + 1);
            for (int q = j; q < e; q++) { g[q] = ga + st * (float)(q - j + 1); gf[q] = 1; }
        }
        j = e;
    }
    for (int j = 0; j < NU; j++) if (!gv[j] && !gf[j]) g[j] = 0;
    for (int j = NU; j < NU + 64; j++) { g[j] = 0; gv[j] = 0; gf[j] = 0; }
    DPROF(5, "w4 native");
    // ---- 4. per native sample: the 357 ns box (tracking value), the chroma products' running sums
    float *restrict vtn = sc->vtn; uint8_t *restrict hv = sc->hv;
    {
        // (box of 8 native samples centred: 0.5, 1 x 7, 0.5; valid where all nine are data, none filled in: the sync
        // edges and levels are measured on it)
        for (int j = 0; j < NU + 64; j++) { vtn[j] = 0; hv[j] = 0; }
        for (int j = 4; j + 4 < NU; j++) {
            float s = 0.5f * (g[j - 4] + g[j + 4]); int ok = gv[j - 4] & gv[j + 4], okf = (gv[j - 4] | gf[j - 4]) & (gv[j + 4] | gf[j + 4]);
            for (int q = -3; q <= 3; q++) { s += g[j + q]; ok &= gv[j + q]; okf &= gv[j + q] | gf[j + q]; }
            vtn[j] = s * 0.125f; hv[j] = (uint8_t)(ok | okf << 1);
        }
    }
    const int chroma = pl->chroma;
    if (chroma) {
        const double fsc = pl->fsc, kf = fsc * (double)Tn / 400.0;     // (subcarrier turns a native sample)
        // phase at native sample 0: the time of buf[0]'s sample (t0 + tt[0] cycles)
        const double ph0 = fmod(((double)pl->t0 + (double)tt[0]) * (fsc / 400.0), 1.0);
        // (the chroma band: native minus its 357 ns box, then [1 2 1] / 4 against the noise far above the subcarrier:
        // FM noise grows with f^2, and up to 11.2 MHz it filled the coherence gate's energy, which then closed on the
        // burst first under noise (colour 1.2 - 1.3 x too strong at 8 - 12 dB after the burst's gain control).
        // Compensated: the native box's sinc and the [1 2 1]'s cos^2 at the subcarrier.)
        static int cf = -1; if (cf < 0) cf = getenv("ARDSP_DMAW_CF") ? atoi(getenv("ARDSP_DMAW_CF")) : 1;   // (1: [1 2 1] / 4; 2: [1 4 6 4 1] / 16)
        const double c2 = cos(M_PI * kf) * cos(M_PI * kf);
        const float gcomp = (float)(1.0 / (sin(M_PI * kf) / (M_PI * kf)) / (cf == 2 ? c2 * c2 : c2));
        float *restrict hr = sc->hr; uint8_t *restrict cv = sc->cv;
        for (int j = 0; j < NU; j++) { const int c = hv[j] & gv[j] & 1; cv[j] = (uint8_t)c; hr[j] = c ? g[j] - vtn[j] : 0; }
        cv[NU] = 0; hr[NU] = 0; cv[NU + 1] = 0; hr[NU + 1] = 0;
        float *restrict Sr = sc->Sr, *restrict Si = sc->Si, *restrict Se = sc->Se, *restrict Sw = sc->Sw;
        float ar = 0, ai = 0, ae = 0, aw = 0;
        Sr[0] = Si[0] = Se[0] = Sw[0] = 0;
        for (int b = 0; b < NU; b += 256) {
            const int e = b + 256 < NU ? b + 256 : NU;
            const double w0 = 2 * M_PI * (ph0 + kf * b), ws = 2 * M_PI * kf;
            float zr = (float)cos(w0), zi = (float)sin(w0); const float rr = (float)cos(ws), ri = (float)sin(ws);
            for (int j = b; j < e; j++) {
                int c3; float y_;
                if (cf == 2) { c3 = j > 1 && cv[j - 2] & cv[j - 1] & cv[j] & cv[j + 1] & cv[j + 2]; y_ = c3 ? 0.0625f * (hr[j - 2] + hr[j + 2]) + 0.25f * (hr[j - 1] + hr[j + 1]) + 0.375f * hr[j] : 0.0f; }
                else { c3 = j > 0 && cv[j - 1] & cv[j] & cv[j + 1]; y_ = c3 ? 0.25f * (hr[j - 1] + hr[j + 1]) + 0.5f * hr[j] : 0.0f; }
                const float ok = (float)c3, hp = y_ * gcomp;
                ar += hp * zr; ai -= hp * zi; ae += hp * hp; aw += ok;
                Sr[j + 1] = ar; Si[j + 1] = ai; Se[j + 1] = ae; Sw[j + 1] = aw;
                const float t_ = zr * rr - zi * ri; zi = zr * ri + zi * rr; zr = t_;
            }
        }
    }
    DPROF(7, "w4 track+chroma");
    // ---- 5. the grid: grid sample m at native position x = xa + m r from buf[0]'s native sample
    const dmaw_fir_t *F = (const dmaw_fir_t *)pl->w4fir;
    int32_t *restrict nb = sc->nb;                                     // (running count of natives not read: filled in or none)
    nb[0] = 0; for (int j = 0; j < NU; j++) nb[j + 1] = nb[j] + ((gf[j] | !gv[j]) & 1);
    const int Mo = M - pl->m_pre;
    const double r = (double)pl->fstep / Tn, xa = ((double)pl->tr0 - (double)tt[0]) / Tn;
    double ps = 0; unsigned pc = 0;
    for (int m = 0; m < Mo; m++) {
        ardsp_smp_t *o = &out[pl->m_pre + m];
        const double x = xa + (double)m * r; int i0 = (int)floor(x); int p = (int)lrint((x - i0) * DMAW_NP);
        if (p == DMAW_NP) { p = 0; i0++; }
        const float fr = (float)p * (1.0f / DMAW_NP);
        if (i0 < DMAW_L + 4 || i0 + DMAW_L + 4 >= NU) { *o = none; o->ps = (float)ps; o->pc = (uint16_t)pc; continue; }
        // (data at the point: the samples either side and one more, real; a filled-in one within the luma's reach
        // marks the sample as next to a fill)
        const int okc = gv[i0 - 1] & gv[i0] & gv[i0 + 1] & gv[i0 + 2] & hv[i0] & hv[i0 + 1] & 1;
        if (!okc) { *o = none; o->ps = (float)ps; o->pc = (uint16_t)pc; continue; }
        const int nearfill = nb[i0 + DMAW_L + 1] != nb[i0 - DMAW_L + 1];
        // (luma: 24 taps as six 4-float vectors; gcc's generic vectors, the same code NEON and ARDSP_SCALAR)
        const float *h = F->h[p], *gg = g + i0 - DMAW_L + 1;
        dma_v4 acc = dma_ld4(h) * dma_ld4(gg);
        for (int j = 4; j < 2 * DMAW_L; j += 4) acc += dma_ld4(h + j) * dma_ld4(gg + j);
        o->vv = (acc[0] + acc[1]) + (acc[2] + acc[3]);
        o->vt = vtn[i0] + fr * (vtn[i0 + 1] - vtn[i0]);
        if (chroma) {
            const int c = i0 + (p >= DMAW_NP / 2), lo = c - DMAW_CB, hi = c + DMAW_CB + 1;
            const float *Sr = sc->Sr, *Si = sc->Si, *Se = sc->Se, *Sw = sc->Sw;
            const float w = Sw[hi] - Sw[lo], sr_ = Sr[hi] - Sr[lo], si_ = Si[hi] - Si[lo], en = Se[hi] - Se[lo];
            const int enough = w >= 12; const float D = w * en + 1e-9f, r1 = 1.0f / (D * (enough ? w : 1.0f));
            float gate = ((sr_ * sr_ + si_ * si_) * (w * r1) - 0.2f) * 6.67f;
            gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
            const float s_ = enough ? gate * (D * r1) : 0;
            o->cu = sr_ * s_; o->cv = si_ * s_;
        } else o->cu = o->cv = 0;
        ps += o->vt; pc++;
        o->ps = (float)ps; o->pc = (uint16_t)pc; o->ok = (uint16_t)(nearfill ? 3 : 1);
    }
    DPROF(9, "w4 output");
    return M;
}
