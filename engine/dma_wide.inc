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
typedef uint16_t dma_u4 __attribute__((vector_size(8)));
#define DMAW_NN 8192                                // native samples a frame (4032 reads + pre tail: ~5800), at most
#define DMAW_L 12                                   // luma FIR: taps -L+1 .. L around the native sample below the grid point
#define DMAW_NP 32                                  // its phases (1/32 native sample = 0.56 ns)
#define DMAW_FILL 40                                // longest stretch of native samples bridged
#define DMAW_CB 11                                  // chroma box: 2 DMAW_CB + 1 native samples (1.03 us)
#define DMAW_CH 256                                 // native samples a chunk of the output pass
#define DMAW_MG 16                                  // and its margin either side (chroma box, [1 2 1])
#define DMAW_AC 256                                 // records a chunk for the angles (their products stay in L1)
// (working set, the box's A55 has 32 KB of L1 and pays dearly for the rest: per record the frequency (f, 4 bytes), its
// native samples and validity (2 bytes); per native sample the frequency (g, 4) and the run of read samples it ends (rl,
// 2). Everything else is made where it is used: the tracking box and the chroma products in the output pass, in a ring
// of 32 native samples.)
struct dmaw_scratch {
    float f[DMA_MAXS]; uint8_t k[DMA_MAXS], stv[DMA_MAXS]; int16_t k3[DMA_MAXS], an[DMA_MAXS];
    float g[DMAW_NN + 64]; uint16_t rl[DMAW_NN + 64]; int32_t gs[DMAW_NN / 2], ge[DMAW_NN / 2];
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
    // (a miss designs both bands: PAL's switch to the narrow one on a weak signal then costs nothing in the plan)
#ifdef ARDSP_DMA_PROF
    const double td0 = dprof_now();
#endif
    dmaw_fir_t *F = &tab[nt < 4 ? nt++ : 3];
    F->a5 = a5; F->b5 = b5; F->c5 = c5; F->pal = pal; dmaw_design(F);
    if (nt < 4) { dmaw_fir_t *G = &tab[nt++]; G->a5 = a5; G->b5 = b5; G->c5 = c5; G->pal = !pal; dmaw_design(G); }
#ifdef ARDSP_DMA_PROF
    // (one-off: its own slot, 31, and out of the plan's slots; dmaperf takes it out of the plan's time)
    { const double dt_ = dprof_now() - td0; ardsp_dma_prof[31] += dt_; ardsp_dma_prof_name[31] = "w4 FIR design"; dprof_t += dt_; }
#endif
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
static int dmaw_oracle(const ardsp_dmahdr_t *h, const uint16_t *s, int64_t s0, dtl4_out_t *o4) {
    static dmaw_oracle_t O; static int init; static dtl_out_t ob; dtl_out_t *o = &ob; static int64_t nat_last;
    if (!init) {
        init = 1; O.tf = getenv("ARDSP_DMAW_TRUTH") ? fopen(getenv("ARDSP_DMAW_TRUTH"), "rb") : NULL;
        if (O.tf) setvbuf(O.tf, NULL, _IOFBF, 1 << 20);              // (whole megabytes: the scratch disks are network mounts)
        int seed = 1; if (getenv("ARDSP_DMAW_ERR")) sscanf(getenv("ARDSP_DMAW_ERR"), "%lf,%lf,%d", &O.pw, &O.pr, &seed);
        O.rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)seed * 0xD1B54A32D192ED03ull;
    }
    o->n = 0; o4->n = 0;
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
    // (as the timeline's record: nat0 / src0, gaps; ang not filled, the stage makes its own)
    o4->n = o->n;
    if (o->n) { o4->nat0 = o->nat[0]; o4->src0 = o->src[0]; }
    for (int i = 0; i < o->n; i++) {
        const int64_t d = o->nat[i] - (i ? o->nat[i - 1] : nat_last) - 1;
        o4->x[i] = o->x[i]; o4->ang[i] = 0; o4->conf[i] = o->conf[i]; o4->gap[i] = (uint8_t)(d < 0 ? 0 : d > 255 ? 255 : d);
        if (d > 255 || d < 0) o4->conf[i] = 0;
    }
    if (o->n) nat_last = o->nat[o->n - 1];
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
// (the two-call form: the evidence made in another thread, in frame order)
struct ardsp_dmaev { int have; dtl4_evf_t f; };
ardsp_dmaev_t *ardsp_dmaev_new(void) { return calloc(1, sizeof(ardsp_dmaev_t)); }
void ardsp_dmaev_free(ardsp_dmaev_t *e) { free(e); }
static dtl_in_t dmaw_in(const ardsp_dmahdr_t *h, const uint16_t *s) {
    const dtl_in_t in = {.first = h->first, .k = h->k, .s = s, .level = h->level, .chain = h->chain, .flags = h->flags, .st_idx = h->st_idx,
                         .st_e90 = h->st_e90, .mode = h->mode, .guard = h->guard};
    return in;
}
int ardsp_dma_evidence(const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_dmaev_t *e) {
    static dtl4_ev_t *ev;
    e->have = 0;
    if (!dmaw_on() || getenv("ARDSP_DMAW_TRUTH") || (h->flags & 4) || h->k < 32 || h->k > 4096) return 0;
    if (!ev) ev = dtl4_ev_new();
    if (!ev) return 0;
    const dtl_in_t in = dmaw_in(h, s);
    dtl4_evidence(ev, &in, &e->f); e->have = 1;
    return 1;
}
static int dmaw_records(const ardsp_dmahdr_t *h, const uint16_t *s, const ardsp_dmaev_t *ev, int64_t s0, dtl4_out_t *o) {
    static int src = -1; static dtl4_t *t4;
    if (src < 0) src = getenv("ARDSP_DMAW_TRUTH") ? 1 : 0;
    if (src) return dmaw_oracle(h, s, s0, o);
    if (!t4) t4 = dtl4_new();
    if (!t4) return -1;
    if (ev && ev->have) return dtl4_push_ev(t4, &ev->f, o);
    const dtl_in_t in = dmaw_in(h, s);
    return dtl4_push(t4, &in, o);
}
static int dmaw_plan_samples(ardsp_tbd_t *tb, const ardsp_dmahdr_t *h, const uint16_t *s, const ardsp_dmaev_t *ev, int64_t s0, int64_t t0, double T,
                             uint16_t *buf, float *tt, int n0, int cap, ardsp_dplan_t *pl) {
    static dtl4_out_t o; static int32_t rel[DTL_MAXOUT]; static dmaw_tb_t W;
    static int edbg = -1, ecnt; if (edbg < 0) edbg = getenv("ARDSP_DMAW_EDBG") != NULL;
    if (dmaw_records(h, s, ev, s0, &o) < 0) return -1;                     // (no timeline: the caller takes the old path)
    pl->nrl = 0; pl->Tn = W.have ? (float)W.Tn : V3_NATIVE_CYC;
    if (o.n == 0) return n0;
    // (the records' native indices: nat0, then 1 + gap on each; read of record q: src0 + q)
    { int32_t a = 0; rel[0] = 0; for (int q = 1; q < o.n; q++) { a += 1 + o.gap[q]; rel[q] = a; } }
#define NAT(q_) (o.nat0 + rel[q_])
    const double rd = tb->A - (double)tb->S * T;                       // (read r at about rd + r T)
    int n = n0;
    // (runs of records without a restart: their times as float steps from the run's first, which is exact in double)
    for (int q = 0; q < o.n && n < cap; ) {
        if (!W.have || o.conf[q] == 0 || NAT(q) <= W.nat_last || NAT(q) - W.nat_last > 4096) {
            // (a fresh start, after lost frames or a restart: the mapping from the reads' own time; the grid fills between)
            if (edbg) fprintf(stderr, "dmaw restart: have %d conf %d nat %lld last %lld q %d\n", W.have, o.conf[q], (long long)NAT(q), (long long)W.nat_last, q);
            W.nat0 = NAT(q); W.t0 = rd + (double)(o.src0 + q) * T; W.Tn = V3_NATIVE_CYC; W.have = 1; W.e = 0;
            n = 0; pl->npre = 0; pl->nrl = 0;
        } else if (NAT(q) - W.nat_last > 3 && n > 0 && pl->nrl < 16) { pl->rl_i[pl->nrl] = (int16_t)n; pl->rl_conf[pl->nrl] = o.conf[q]; pl->nrl++; }
        // (the run: up to the next conf 0 (the only place a step can be over 256 or the count restart); reloads: a gap
        // over 2)
        const int em = q + (cap - n) < o.n ? q + (cap - n) : o.n;
        const uint8_t *z0 = em > q + 1 ? memchr(o.conf + q + 1, 0, (size_t)(em - q - 1)) : NULL; const int e = z0 ? (int)(z0 - o.conf) : em;
        for (int i = q + 1; i < e; i++) if (o.gap[i] > 2 && pl->nrl < 16) { pl->rl_i[pl->nrl] = (int16_t)(n + i - q); pl->rl_conf[pl->nrl] = o.conf[i]; pl->nrl++; }
        const int32_t ra = rel[q]; const float tb = (float)(W.t0 + (double)(NAT(q) - W.nat0) * W.Tn - (double)t0), Tf = (float)W.Tn;
        memcpy(buf + n, o.x + q, sizeof(uint16_t) * (size_t)(e - q));
        for (int i = q; i < e; i++) tt[n + i - q] = tb + (float)(rel[i] - ra) * Tf;
        n += e - q; W.nat_last = NAT(e - 1); q = e;
    }
    pl->Tn = (float)W.Tn;
    {
        double e = 0; int c = 0; for (int q = 0; q < o.n; q += 64) { e += rd + (double)(o.src0 + q) * T - (W.t0 + (double)(NAT(q) - W.nat0) * W.Tn); c++; }
        if (c) {
            e /= c; W.e = e;
            // (re-base at the last record, so that a new period applies from here on and nothing before moves)
            W.t0 += (double)(W.nat_last - W.nat0) * W.Tn; W.nat0 = W.nat_last;
            if (fabs(e) > 100000.0) { W.t0 += e; W.Tn = V3_NATIVE_CYC; e = 0; }
            else {
                static double g1 = -1; if (g1 < 0) g1 = getenv("ARDSP_DMAW_TG") ? 1.0 / atof(getenv("ARDSP_DMAW_TG")) : 1.0 / 16384;
                const double span = (double)rel[o.n - 1] + 1.0;
                W.t0 += g1 * e; W.Tn += 0.25 * g1 * g1 * e / span;
                if (W.Tn < 0.999 * V3_NATIVE_CYC) W.Tn = 0.999 * V3_NATIVE_CYC;
                if (W.Tn > 1.001 * V3_NATIVE_CYC) W.Tn = 1.001 * V3_NATIVE_CYC;
            }
        }
        pl->w4e = e;
        if (edbg) fprintf(stderr, "dmaw e %d %.1f Tn %.7f n %d nat %lld\n", ecnt++, c ? e : 0.0, W.Tn, o.n, (long long)o.nat0);
    }
#undef NAT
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
    // ---- 1. records: power (for the receiver's off times), the phase advance of each step (an: 1/65536 turn), native
    // samples of each step (kk, from the times' steps). In integers as the timeline's evidence: I / Q less the DC in
    // 1/4 LSB, the IQ correction in Q15 (kept: without it the synthetic PAL 10 dB saturation 0.74 against 0.84), the
    // products in int32, their angle as dtl4's ang_s (atan2 from (|X| - |Y|) / (|X| + |Y|)); flat passes over chunks
    // of DMAW_AC that the compiler vectorises, the same arithmetic NEON and ARDSP_SCALAR.
    float *restrict f = sc->f, *restrict a2 = sc0->a2; uint8_t *restrict kk = sc->k; int16_t *restrict an = sc->an;
    int NU;
    {
        const int32_t dI4 = (int32_t)lrintf(4.0f * pl->dI), dQ4 = (int32_t)lrintf(4.0f * pl->dQ), QA = (int32_t)lrintf(pl->qa * 32768.0f), QB = (int32_t)lrintf(pl->qb * 32768.0f);
        int32_t xs[DMAW_AC + 1], ys[DMAW_AC + 1]; xs[0] = ys[0] = 0;
        for (int c0 = 0; c0 < n; c0 += DMAW_AC) {
            const int c = c0 + DMAW_AC < n ? DMAW_AC : n - c0; const uint16_t *restrict B = buf + c0;
            for (int i = 0; i < c; i++) {
                const int32_t I4 = 4 * (int8_t)(B[i] & 0xff) - dI4, Q4 = 4 * (int8_t)(B[i] >> 8) - dQ4, Qc = Q4 + ((Q4 * QA + I4 * QB + 16384) >> 15);
                xs[i + 1] = I4; ys[i + 1] = Qc; a2[c0 + i] = (float)(I4 * I4 + Qc * Qc) * (1.0f / 16);
            }
            for (int i = 0; i < c; i++) {
                const int32_t re = xs[i + 1] * xs[i] + ys[i + 1] * ys[i], im = ys[i + 1] * xs[i] - xs[i + 1] * ys[i];
                const float X = (float)re, Y = (float)im, ax = fabsf(X), ay = fabsf(Y), den = ax + ay < 0.5f ? 0.5f : ax + ay;
                const float vq = (ax - ay) / den, v2 = vq * vq;
                const float ps = 8192.0f + vq * (10381.9652f + v2 * (-3011.1773f + v2 * 827.565931f)), ph = 16384.0f - (re < 0 ? -ps : ps);
                an[c0 + i] = (int16_t)(int32_t)(im < 0 ? -ph : ph);
            }
            xs[0] = xs[c]; ys[0] = ys[c];
        }
        an[0] = 0; kk[0] = 0; int32_t su = 0;
        for (int i = 1; i < n; i++) {
            float q = (tt[i] - tt[i - 1]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q;
            kk[i] = (uint8_t)(int32_t)q;
        }
        for (int i = 1; i < n; i++) su += kk[i];
        NU = su + 1;
    }
    if (NU > DMAW_NN) return 0;
    DPROF(1, "w4 samples+angles");
    {   // receiver's off time (as v3): rates in records
        const float rate = 400.0f / pl->T;
        dma_valid(sc0, n, pl->a2rec, (int)lrintf(0.69f * rate), (int)lrintf(1.84f * rate), (int)lrintf(0.92f * rate));
    }
    // ---- 2. step frequencies on their own alias inside the window: P frac(th - (wtop / P - 1)) + wtop - P with
    // P = 22.4 / k MHz, the fraction in 1/65536 turn (the timeline's unit of angle): no floor, the wrap of 16 bits
    uint8_t *restrict stv = sc->stv; const uint8_t *restrict v = sc0->v;
    const float wtop = pl->wtop;
    stv[0] = 0; int n3 = 0;
    {
        float Pk[4], Bk[4]; int32_t Wk[4];
        for (int k = 0; k < 4; k++) { const float P = k ? 22.4f / (float)k : 1.0f; Pk[k] = P * (1.0f / 65536); Bk[k] = wtop - P; Wk[k] = (int32_t)lrintf((wtop / P - 1.0f) * 65536.0f); }
        const float P1 = Pk[1], P2 = Pk[2], P3 = Pk[3], B1 = Bk[1], B2 = Bk[2], B3 = Bk[3]; const int32_t W1 = Wk[1], W2 = Wk[2], W3 = Wk[3];
        for (int i = 1; i < n; i++) {                                  // (selects, no table: vectorised)
            const int32_t k = kk[i], Wi = k == 1 ? W1 : k == 2 ? W2 : W3;
            const float P = k == 1 ? P1 : k == 2 ? P2 : P3, Bi = k == 1 ? B1 : k == 2 ? B2 : B3;
            f[i] = P * (float)(uint16_t)(an[i] - Wi) + Bi;
            stv[i] = (uint8_t)(v[i] & v[i - 1] & ((uint32_t)(k - 1) < 3u));
        }
        // (the valid steps of three, for the click pass: eight at a time, a word looked into only where a byte may be one)
        int i = 1;
        for (; i + 8 <= n; i += 8) {
            uint64_t a_, b_; memcpy(&a_, kk + i, 8); memcpy(&b_, stv + i, 8);
            const uint64_t x_ = a_ ^ 0x0303030303030303ull, z_ = (x_ - 0x0101010101010101ull) & ~x_ & (b_ << 7) & 0x8080808080808080ull;
            if (z_) for (int l = 0; l < 8; l++) { sc->k3[n3] = (int16_t)(i + l); n3 += stv[i + l] & (kk[i + l] == 3); }
        }
        for (; i < n; i++) { sc->k3[n3] = (int16_t)i; n3 += stv[i] & (kk[i] == 3); }
    }
    DPROF(3, "w4 freq");
    // ---- click repair (v3's median rule, ARDSP_CR=3) at low C/N; the k = 3 steps always
    {
        const int all = pl->lowcn && pl->cr >= 3; const float big = v3_cr_big, near = v3_cr_near;
        for (int qi = 0; qi < (all ? n - 1 : n3); qi++) {           // (all steps at low C/N, else the list of threes)
            const int q = all ? qi + 1 : sc->k3[qi];
            if (!stv[q]) continue;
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
    // ---- 3. the uniform 22.4 MS/s frequency (native sample j: the mean over (j - 1, j]); rl[j]: read samples in a
    // row up to j (0: not read, filled in or nothing); the stretches not read between two read ones listed (gs, ge)
    float *restrict g = sc->g; uint16_t *restrict rl = sc->rl;
    {
        const int curv = dmaw_curv(); int a = 1, last = 1, ng = 0, run = 0;   // (a: first native sample of the step; last: end of the samples written)
        g[0] = 0; rl[0] = 0;
        for (int i = 1; i < n; i++) {
            const int k = kk[i];
            if (!stv[i]) { a += k; continue; }
            if (last < a) {                                             // (not read: marked; listed if after a read one)
                for (int j = last; j < a; j++) { g[j] = 0; rl[j] = 0; }
                if (last > 1 && a - last <= DMAW_FILL) { sc->gs[ng] = last; sc->ge[ng] = a; ng++; }
                run = 0;
            }
            if (k == 2 && curv && stv[i - 1] && i + 1 < n && stv[i + 1]) {
                // (the frequency as a straight line through the steps around: slope from the neighbours' centres)
                const float sl = (f[i + 1] - f[i - 1]) / (0.5f * (float)(kk[i] + kk[i + 1]) + 0.5f * (float)(kk[i - 1] + kk[i]));
                g[a] = f[i] - 0.5f * sl; g[a + 1] = f[i] + 0.5f * sl;
            } else { g[a] = f[i]; g[a + 1] = f[i]; g[a + 2] = f[i]; }   // (three always, k of them kept: the next step or the tail writes from a + k)
            rl[a] = (uint16_t)(run + 1); rl[a + 1] = (uint16_t)(run + 2); rl[a + 2] = (uint16_t)(run + 3);
            run += k; if (run > 60000) run = 60000;
            a += k; last = a;
        }
        for (int j = last; j < NU + 64; j++) { g[j] = 0; rl[j] = 0; }
        // (short stretches without a valid step: a straight line between the values either side, rl stays 0)
        for (int q = 0; q < ng; q++) {
            const int j = sc->gs[q], e = sc->ge[q]; const float ga = g[j - 1], gb = g[e], st = (gb - ga) / (float)(e - j + 1);
            for (int t = j; t < e; t++) g[t] = ga + st * (float)(t - j + 1);
        }
    }
    DPROF(5, "w4 native");
    // ---- 4. the grid: grid sample m at native position x = xa + m r from buf[0]'s native sample (in 2^-32 native
    // samples), in chunks of DMAW_CH native samples (their working arrays on the stack, in L1). Per chunk, natives
    // [b - DMAW_MG, e + DMAW_MG): the tracking value (357 ns box: 0.5, 1 x 7, 0.5 native samples; valid where all nine
    // are read), the chroma band ([1 2 1] / 4 on native less its box), its products with the subcarrier and their
    // running sums (four natives at a time; the four sums of a native in one vector). Then each grid sample in [b, e):
    // luma (polyphase FIR), the tracking value, chroma (the products summed over 2 DMAW_CB + 1 natives, the coherence
    // gate).
    // (chroma: FM noise grows with f^2, and up to 11.2 MHz it filled the coherence gate's energy, which then closed on
    // the burst first under noise (colour 1.2 - 1.3 x too strong at 8 - 12 dB after the burst's gain control): hence the
    // [1 2 1]. Compensated: the native box's sinc and the [1 2 1]'s cos^2 at the subcarrier.)
    const dmaw_fir_t *F = (const dmaw_fir_t *)pl->w4fir;
    const int Mo = M - pl->m_pre, chroma = pl->chroma;
    const int64_t R32 = llrint((double)pl->fstep / Tn * 4294967296.0), X32 = llrint(((double)pl->tr0 - (double)tt[0]) / Tn * 4294967296.0);
    const double fsc = pl->fsc, kf = fsc * (double)Tn / 400.0;         // (subcarrier turns a native sample)
    const double ph0 = fmod(((double)pl->t0 + (double)tt[0]) * (fsc / 400.0), 1.0);   // (at native sample 0: buf[0]'s time)
    const float gcomp = (float)(1.0 / (sin(M_PI * kf) / (M_PI * kf)) / (cos(M_PI * kf) * cos(M_PI * kf)));
    const dma_v4 q4 = dma_bc4(0.25f), h4 = dma_bc4(0.5f), rr = dma_bc4((float)cos(8 * M_PI * kf)), ri = dma_bc4((float)sin(8 * M_PI * kf));
    enum { CH = DMAW_CH, MG = DMAW_MG, LN = DMAW_CH + 2 * DMAW_MG + 8 };
    float vt[LN], hr[LN + 8], okb[LN + 8]; dma_v4 BR[LN / 4 + 2], BI[LN / 4 + 2], BE[LN / 4 + 2], BW[LN / 4 + 2];
    double ps = 0; unsigned pc = 0; int m = 0, mc = -2; float cu_ = 0, cv_ = 0;
    static int hold = -1; if (hold < 0) hold = getenv("ARDSP_DMAW_CH2") ? atoi(getenv("ARDSP_DMAW_CH2")) : 1;
#define DMAW_POS(m_, i0_, p_) { const int64_t X_ = X32 + (int64_t)(m_) * R32; i0_ = (int)(X_ >> 32); p_ = (int)((((uint64_t)X_ & 0xffffffffu) + (1u << 26)) >> 27); if (p_ == DMAW_NP) { p_ = 0; i0_++; } }
    for (int b = DMAW_L + 4; b < NU && m < Mo; b += CH) {
        const int e = b + CH < NU ? b + CH : NU, lo = b - MG;
        { int i0, p; DMAW_POS(m, i0, p); (void)p; if (i0 >= e) continue; }   // (no grid sample in this chunk: next)
        // (local index t: native lo + t; hr and okb (read: 1, else 0) four further, room for the [1 2 1]'s t - 1.
        // Four natives at a time; the first chunk from native 4 on (the box reaches 4 back).)
        const int nl = (e + MG - lo + 3) & ~3, ts = lo >= 4 ? 0 : 4;
        for (int t = 0; t < ts + 4; t++) { vt[t] = 0; hr[t] = 0; okb[t] = 0; }
        {
            const dma_v4 c8 = dma_bc4(0.125f), gc = dma_bc4(gcomp);
            for (int t = ts; t < nl + 4; t += 4) {
                const float *G = g + lo + t;
                const dma_v4 s7 = ((dma_ld4(G - 3) + dma_ld4(G - 2)) + (dma_ld4(G - 1) + dma_ld4(G))) + ((dma_ld4(G + 1) + dma_ld4(G + 2)) + dma_ld4(G + 3));
                const dma_v4 v_ = (s7 + h4 * (dma_ld4(G - 4) + dma_ld4(G + 4))) * c8;
                // (read: nine in a row up to native + 4, the tracking box around it all read)
                dma_u4 r4; memcpy(&r4, rl + lo + t + 4, sizeof r4);
                const dma_v4 ok = __builtin_convertvector(__builtin_convertvector(r4, dma_v4i) >= 9, dma_v4) * dma_bc4(-1.0f);
                dma_st4(vt + t, v_); dma_st4(okb + t + 4, ok); dma_st4(hr + t + 4, (dma_ld4(G) - v_) * gc * ok);
            }
        }
        if (chroma) {
            dma_v4 zr, zi;
            for (int l = 0; l < 4; l++) { const double w = 2 * M_PI * (ph0 + kf * (double)(lo + l)); zr[l] = (float)cos(w); zi[l] = (float)sin(w); }
            BR[0] = BI[0] = BE[0] = BW[0] = dma_bc4(0.0f);
            for (int t = 0; t < nl; t += 4) {
                const dma_v4 ok = dma_ld4(okb + t + 3) * dma_ld4(okb + t + 4) * dma_ld4(okb + t + 5);   // ([1 2 1] on three read ones)
                const dma_v4 y = (q4 * (dma_ld4(hr + t + 3) + dma_ld4(hr + t + 5)) + h4 * dma_ld4(hr + t + 4)) * ok;
                // (running sums by blocks of four natives, lane by lane: the box is quantised to blocks)
                const int bb = t >> 2;
                BR[bb + 1] = BR[bb] + y * zr; BI[bb + 1] = BI[bb] - y * zi; BE[bb + 1] = BE[bb] + y * y; BW[bb + 1] = BW[bb] + ok;
                const dma_v4 t_ = zr * rr - zi * ri; zi = zr * ri + zi * rr; zr = t_;
            }
        }
        for (; m < Mo; m++) {
            ardsp_smp_t *o = &out[pl->m_pre + m];
            int i0, p; DMAW_POS(m, i0, p);
            if (i0 >= e) break;
            // (data at the point: the box's nine samples read around both natives either side; near a fill: one not
            // read within the luma's reach)
            if (i0 < DMAW_L + 4 || i0 + DMAW_L + 4 >= NU || rl[i0 + 5] < 10) { *o = none; o->ps = (float)ps; o->pc = (uint16_t)pc; continue; }
            const int nearfill = rl[i0 + DMAW_L] < 2 * DMAW_L;
            // (luma: 24 taps as six 4-float vectors; gcc's generic vectors, the same code NEON and ARDSP_SCALAR)
            const float *h = F->h[p], *gg = g + i0 - DMAW_L + 1;
            dma_v4 acc = dma_ld4(h) * dma_ld4(gg);
            for (int j = 4; j < 2 * DMAW_L; j += 4) acc += dma_ld4(h + j) * dma_ld4(gg + j);
            o->vv = (acc[0] + acc[1]) + (acc[2] + acc[3]);
            const int ti = i0 - lo;
            o->vt = vt[ti] + (float)p * (1.0f / DMAW_NP) * (vt[ti + 1] - vt[ti]);
            if (chroma && hold && (m & 1) && m == mc + 1) { o->cu = cu_; o->cv = cv_; }   // (every other grid sample's chroma held: the 1 us box makes it smooth; ARDSP_DMAW_CH2=0 computes each: quality the same, colour noise +-0.2, hue +-0.2 deg)
            else if (chroma) {
                // (the box: the six blocks (24 natives, 1.07 us) whose centre is nearest the point, within 1.5 natives)
                const int bs = (ti + (p >= DMAW_NP / 2) - 10) >> 2;
                const dma_v4 dr = BR[bs + 6] - BR[bs], di = BI[bs + 6] - BI[bs], de = BE[bs + 6] - BE[bs], dw = BW[bs + 6] - BW[bs];
                const float sr_ = (dr[0] + dr[1]) + (dr[2] + dr[3]), si_ = (di[0] + di[1]) + (di[2] + di[3]), en = (de[0] + de[1]) + (de[2] + de[3]), w = (dw[0] + dw[1]) + (dw[2] + dw[3]);
                const int enough = w >= 12; const float D = w * en + 1e-9f, r1 = 1.0f / (D * (enough ? w : 1.0f));
                float gate = ((sr_ * sr_ + si_ * si_) * (w * r1) - 0.2f) * 6.67f;
                gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
                const float s_ = enough ? gate * (D * r1) : 0;
                o->cu = cu_ = sr_ * s_; o->cv = cv_ = si_ * s_; mc = m;
            } else o->cu = o->cv = 0;
            ps += o->vt; pc++;
            o->ps = (float)ps; o->pc = (uint16_t)pc; o->ok = (uint16_t)(nearfill ? 3 : 1);
        }
    }
#undef DMAW_POS
    for (; m < Mo; m++) { ardsp_smp_t *o = &out[pl->m_pre + m]; *o = none; o->ps = (float)ps; o->pc = (uint16_t)pc; }
    DPROF(9, "w4 output");
    return M;
}
