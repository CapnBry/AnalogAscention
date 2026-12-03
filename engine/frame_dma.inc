// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// ---------------------------------------------------------------- stage 1, DMA stream ('AAD1', radio image variant 121c035b)
// Included by ardsp.c after the v3 stage 1 (it uses that one's options and helpers; nothing of v3 is changed).
// sessions/2026-12-04/dmastream/ENGINE_INTERFACE.md has the stream; sessions/2026-12-04/dmaengine/NOTES.md the design
// and its measurements.
//
// The radio's DMA reads one chain's tap without any pause, every ~24.77 cycles (16.15 MS/s), with no stamp per read: a
// frame's header gives the radio's cycle counter against the number of items written, so read times come from a
// smoothed line through those (ardsp_dma_plan). The tap itself runs at
//   - 22.4 MS/s (filter code 4, "wide"): each read is 1 or 2 native samples after the one before (k), on a pattern
//     fixed by the reads' timing against the native clock (7 samples every 125 cycles). The reads are not on a rigid
//     grid (bus arbitration: the timing walks by several cycles over a few hundred reads), so the pattern is found from
//     the data (dma_kvote): each step whose two candidate frequencies (k = 1, 2) differ enough against the step before
//     is "told" (decision feedback); a read-phase interval of the native clock is tracked forwards and backwards
//     through the told steps (allowing DMA_DRIFT a read) and intersected, and each step takes the k of that phase,
//     unless its own tell is clear (ARDSP_DMATOLD MHz). Residual: ~5 % of k wrong at the measured read jitter.
//   - ~11.16 MS/s (codes 0-3, "narrow"): the DMA reads 31 % of the values twice. The repeats are dropped where the
//     hold grid (followed in read units from the repeats' phase, as tools/dedup.py) says one is due, and each kept
//     sample gets the time of the hold boundary before it: one native sample a step, the alias 11.16 MHz apart (the
//     filter passes +-5.1 MHz), nothing to decide. The hold period follows the drift of the repeats' phase.
// Per step: phase advance -> frequency on the step's own alias (k = 1: 22.4 MHz, k = 2: 11.2, narrow: 11.16) inside the
// window of the levels, click repair as in v3 (ARDSP_CR=3), weak samples and the sweep hole as in v3. Then the
// frequency is integrated to phase at the native sample times and differenced over a uniform fine grid of twice the
// output rate (16.8 MS/s, each fine value the mean frequency over its 59.5 ns), filtered there (the luma filter: v3's
// response up to 4 MHz, nothing above 4.6 MHz, so the output grid's 8.4 MS/s gets no alias; the tracking path: a 357 ns
// mean as v3's three steps; chroma: v3's products and gate over a 1 us box) and taken at every second fine sample.
// The output is v3's: ardsp_smp_t on the 8.4 MS/s grid, so the tracker (stage 2) is the same for both sample paths.
#define DMA_PRE 64                                 // samples of the frame before kept in front of each frame (filter support, vote)
#define DMA_MAXS (4096 + DMA_PRE + 8)
#define DMA_FL 8                                   // luma filter: 2 DMA_FL + 1 taps on the fine grid
#define DMA_WOFF 8.93f                             // read lag against the native sample, mean (half a 22.4 MS/s sample): the CPU path's convention
struct ardsp_dscratch {
    float I[DMA_MAXS], Q[DMA_MAXS], th[DMA_MAXS], f[DMA_MAXS], tau[DMA_MAXS];
    uint8_t v[DMA_MAXS], stv[DMA_MAXS], kk[DMA_MAXS], dv[DMA_MAXS], dm[DMA_MAXS];
    double ph[DMA_MAXS];
    float g[2 * 8192 + 64]; uint8_t gv[2 * 8192 + 64];
    float pr[2 * 8192 + 64], pi[2 * 8192 + 64], pw[2 * 8192 + 64], pe[2 * 8192 + 64], pt[2 * 8192 + 64];
};
static inline uint32_t dma_u32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
int ardsp_dma_parse(const uint8_t *p, int len, ardsp_dmahdr_t *h, const uint16_t **smp) {
    if (len < 46 || memcmp(p, "AAD1", 4)) return 0;
    h->seq = dma_u32(p + 4); h->k = dma_u32(p + 8); h->first = dma_u32(p + 12); h->mcycle = dma_u32(p + 16); h->items = dma_u32(p + 20);
    h->mode = p[24]; h->chain = p[25]; h->flags = p[26]; h->level = p[27]; h->lost = dma_u32(p + 28); h->busy = dma_u32(p + 32);
    h->r9f8 = dma_u32(p + 36); h->maxgap = p[40] | p[41] << 8; h->maxfill = p[42] | p[43] << 8; h->bad = p[44] | p[45] << 8;
    if (h->k > 8192 || 46 + 2 * (int)h->k > len) return 0;
    *smp = (const uint16_t *)(const void *)(p + 46);                 // (little-endian hosts; 2-aligned when p is)
    return 1;
}
ardsp_dscratch_t *ardsp_dma_scratch_new(void) { return calloc(1, sizeof(struct ardsp_dscratch)); }

// the luma filter on the fine grid (16.8 MS/s): least squares against v3's five-tap response (taps a, b, c at 8.696 MS/s,
// its null on the NTSC subcarrier) up to 4.0 MHz, divided by the fine samples' own mean (sinc), zero from 4.6 MHz on
static void dma_design(float a5, float b5, float c5, float *h) {
    enum { NF = 400 }; const int L = DMA_FL; double A[DMA_FL + 1][DMA_FL + 2]; memset(A, 0, sizeof A);
    const double fsr = 400.0 / V3_READ_CYC, ff = 16.8;
    for (int q = 0; q <= NF; q++) {
        const double fr = 8.4 * q / NF; double t, w;
        if (fr <= 4.0) {
            const double x = 2 * M_PI * fr / fsr, s = fr > 0 ? sin(M_PI * fr / ff) / (M_PI * fr / ff) : 1;
            t = (c5 + 2 * b5 * cos(x) + 2 * a5 * cos(2 * x)) / s; w = 1;
        } else if (fr >= 4.6) { t = 0; w = 4; } else continue;
        double bas[DMA_FL + 1]; bas[0] = 1; for (int k = 1; k <= L; k++) bas[k] = 2 * cos(2 * M_PI * fr * k / ff);
        for (int i = 0; i <= L; i++) { for (int j = 0; j <= L; j++) A[i][j] += w * bas[i] * bas[j]; A[i][L + 1] += w * bas[i] * t; }
    }
    for (int c = 0; c <= L; c++) {                                   // (Gauss-Jordan; the matrix is well conditioned)
        int p = c; for (int r = c + 1; r <= L; r++) if (fabs(A[r][c]) > fabs(A[p][c])) p = r;
        for (int k = 0; k <= L + 1; k++) { const double t = A[c][k]; A[c][k] = A[p][k]; A[p][k] = t; }
        for (int r = 0; r <= L; r++) if (r != c) { const double m = A[r][c] / A[c][c]; for (int k = c; k <= L + 1; k++) A[r][k] -= m * A[c][k]; }
    }
    double s = 0; for (int k = 0; k <= L; k++) { h[k] = (float)(A[k][L + 1] / A[k][k]); s += k ? 2 * h[k] : h[k]; }
    for (int k = 0; k <= L; k++) h[k] = (float)(h[k] / s);           // (exactly 1 at DC)
}

static inline int64_t dma_unwrap(uint64_t *hi, uint32_t *last, int *have, uint32_t v) {
    if (*have && v < *last && *last - v > 0x80000000u) *hi += 1ull << 32;
    *last = v; *have = 1;
    return (int64_t)(*hi | v);
}

int ardsp_dma_plan(ardsp_t *d, ardsp_tbd_t *tb, const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_dplan_t *pl,
                   uint16_t *buf, float *tt, int cap) {
    v3_rx_init();
    if (v3_l5c == 0) { const char *e = getenv("ARDSP_L5"); v3_set_l5(e ? atof(e) : 0.85); v3_l5g = (float)(e ? atof(e) : 0.85); }
    const int k = (int)h->k;
    pl->n = 0; pl->m_pre = pl->m_main = 0; pl->fill = 0; pl->hold = 0;
    if (h->flags & 4) { tb->have = 0; tb->npre = 0; return 0; }     // (error frame: the stream is over)
    if (k < 32 || k > 4096) return 0;
    // ---- time base: absolute sample index and radio time; t(s) = A + (s - S) T, A a smoothed anchor on the frame stamps
    const int64_t s0 = dma_unwrap(&tb->s_hi, &tb->s_last, &tb->s_have, h->first);
    const int64_t mc = dma_unwrap(&tb->mc_hi, &tb->mc_last, &tb->mc_have, h->mcycle);
    const int64_t it = s0 + (int64_t)(uint32_t)(h->items - h->first);      // (items written, on the same 64-bit count)
    int contig = tb->have && s0 == tb->s_next && !(h->flags & 8) && h->chain == tb->chain;
    // (the stamps: mcycle is when `items` samples were written; the rate from consecutive stamps, smoothed; the anchor
    // follows each stamp a quarter of the way: the stamps jitter by the packing's delay, the reads themselves wander)
    if (!tb->have || tb->T < 15 || tb->T > 40) {
        if (!(tb->T >= 15 && tb->T <= 40)) { tb->T = tb->T0 > 0 ? tb->T0 : 24.766; tb->c_abs = -1; }
        tb->A = (double)mc; tb->S = it; tb->it_p = it; tb->mc_p = mc; tb->nst = 0;
    } else {
        const int64_t di = it - tb->it_p;
        if (di > 500 && di < 4000000) {
            const double Tm = (double)(mc - tb->mc_p) / (double)di;
            if (Tm >= 15 && Tm <= 40) { tb->T = tb->nst == 0 ? Tm : tb->nst < 4 ? 0.5 * (tb->T + Tm) : tb->T + 0.05 * (Tm - tb->T); tb->nst++; }
        }
        tb->it_p = it; tb->mc_p = mc;
        const double pred = tb->A + (double)(it - tb->S) * tb->T, err = (double)mc - pred;
        if (fabs(err) > 20000.0 || it - tb->S > 4000000 || it <= tb->S) tb->A = (double)mc;   // (a jump: start afresh)
        else tb->A = pred + 0.25 * err;
        tb->S = it;
    }
    const double T = tb->T;
    pl->chain = h->chain & 1; pl->T = (float)T;
    // ---- wide or narrow: the share of repeated values among the receiver-on reads
    int nrep = 0, non = 0;
    for (int i = 1; i < k; i++) { if (s[i]) { non++; nrep += s[i] == s[i - 1]; } }
    const int narrow = non > 200 && nrep * 100 > non * 15;
    if (narrow != tb->narrow) contig = 0, tb->npre = 0;
    tb->narrow = narrow; pl->wide = !narrow;
    // ---- the frame's samples with their times (cycles from t0); first the kept tail of the frame before
    int64_t t0 = (int64_t)floor(tb->A + (double)(s0 - tb->S) * T);
    int n = 0;
    if (contig && tb->npre > 0) {
        for (int i = 0; i < tb->npre; i++) { buf[n] = tb->pre_s[i]; tt[n] = (float)(tb->pre_t[i] - (double)t0); n++; }
    } else tb->npre = 0;
    pl->npre = n;
    if (!narrow) {
        for (int i = 0; i < k && n < cap; i++) { buf[n] = s[i]; tt[n] = (float)((double)(s0 + i - tb->S) * T + tb->A - (double)t0); n++; }
        tb->nt_have = 0;
    } else {
        // The tap holds each value p reads (35.85 cycles / the read period: ~1.447), so a read repeats the one before
        // exactly where no hold boundary fell between them. The grid is followed in read units, as tools/dedup.py
        // does (sessions/2026-12-04/dmastream): psi = n / p mod 1, and z the running mean (1/8) of e^(2 pi i psi) over
        // the repeats, whose angle mu is the middle of the band of psi where repeats happen. A read equal to the one
        // before is dropped when psi is within 1 / 2p of mu (due), kept when not (a real pair of equal values). A kept
        // sample took its value at the hold boundary before it: g p reads back, g = frac(psi - mu + (1 + 1/p) / 2)
        // (below 1/p for a new value; where the data say new and the grid did not expect it, the nearer end of that step). p itself from
        // the share of repeats (1 - 1/p), averaged over frames.
        if (!tb->nt_have || !contig) { tb->zr = tb->zi = 0; tb->xp = s[0] ^ 1; tb->psi = 0; tb->nt_have = 1; if (!(tb->pr > 1.3 && tb->pr < 1.6)) tb->pr = 35.85 / T; }
        const float ip = (float)(1.0 / tb->pr), cen = 0.5f * (1.0f + ip), due_w = 0.5f * ip;
        float zr = tb->zr, zi = tb->zi, psi = tb->psi, mu = 0; uint16_t xp = tb->xp;
        int havez = zr * zr + zi * zi > 0.04f, nrep = 0, non = 0;
        if (havez) mu = (float)atan2_u(zi, zr) * (1.0f / 65536.0f);
        const int havez0 = havez; const float mu0 = mu;
        const double tbase = tb->A + (double)(s0 - tb->S) * T - (double)t0;
        const float tbf = (float)tbase, Tf = (float)T, prT = (float)(tb->pr * T);   // (frame-relative: float is enough)
        for (int i = 0; i < k && n < cap; i++) {
            psi += ip; if (psi >= 1.0f) psi -= 1.0f;
            const uint16_t x = s[i]; const int eq = x == xp; xp = x;
            if (x) { non++; nrep += eq; }
            float dl = psi - mu; dl -= floorf(dl + 0.5f);
            if (eq && (!havez || fabsf(dl) < due_w)) {                  // a repeat: dropped, and the grid learns from it
                if (!x) continue;                                       // (not from the receiver's off time: all zeros)
                const unsigned ix = (unsigned)(int)(psi * 1024.0f) & 1023u;
                zr = 0.875f * zr + 0.125f * CL[ix]; zi = 0.875f * zi + 0.125f * CL[(ix - 256) & 1023];
                havez = zr * zr + zi * zi > 0.04f;
                if (havez) mu = (float)atan2_u(zi, zr) * (1.0f / 65536.0f);
                continue;
            }
            float g = havez ? psi - mu + cen : 0.5f * ip; g -= floorf(g);
            if (g > ip - 0.01f) g = g > 0.5f * (1.0f + ip) ? 0.01f : ip - 0.01f;   // (the nearer end of the step that the data say has it)
            buf[n] = x; tt[n] = tbf + (float)i * Tf - g * prT; n++;
        }
        tb->zr = zr; tb->zi = zi; tb->psi = psi; tb->xp = xp;
        static int dbg2 = -1; if (dbg2 < 0) dbg2 = getenv("ARDSP_DMADBG") && atoi(getenv("ARDSP_DMADBG")) >= 2;
        if (dbg2) {
            int hb[8] = {0}; double sd = 0; int cnt = 0;
            for (int i = pl->npre + 1; i < n; i++) { const float dd = tt[i] - tt[i - 1]; hb[dd < 30 ? 0 : dd < 34 ? 1 : dd < 35.5f ? 2 : dd < 36.2f ? 3 : dd < 38 ? 4 : dd < 45 ? 5 : dd < 70 ? 6 : 7]++; if (dd > 30 && dd < 42) { sd += (dd - 35.85) * (dd - 35.85); cnt++; } }
            fprintf(stderr, "dma narrow: kept %d of %d, p %.4f, dt <30 %d <34 %d <35.5 %d ~35.85 %d <38 %d <45 %d <70 %d more %d, rms %.2f\n", n - pl->npre, k, tb->pr, hb[0], hb[1], hb[2], hb[3], hb[4], hb[5], hb[6], hb[7], cnt ? sqrt(sd / cnt) : 0);
        }
        // p: the repeats' phase mu drifts by (1/p_true - 1/p) a read; followed as a loop (gain 1/4 a frame). (The share of
        // repeats would say it too, but a carrier near the LO repeats by itself, and that biases it.)
        if (havez0 && havez && k > 1000) {
            float dmu = mu - mu0; dmu -= floorf(dmu + 0.5f);
            const double ipn = 1.0 / tb->pr + 0.25 * (double)dmu / (double)k, pm = 1.0 / ipn;
            if (pm > 1.40 && pm < 1.50) tb->pr = pm;
        } else if (non > 1000 && !havez0) { const double rf = (double)nrep / non, pm = 1.0 / (1.0 - rf); if (pm > 1.40 && pm < 1.50) tb->pr += 0.05 * (pm - tb->pr); }
        tb->Tn = tb->pr * T;
    }
    pl->n = n; pl->t0 = t0; pl->Tn = narrow ? (float)tb->Tn : V3_NATIVE_CYC;
    {   // the native clock's phase the frames before found (a starting point for this one's; written back by the work)
        const double cr = (double)tb->c_abs + (double)t0 * (7.0 / 125.0);
        pl->c_prev = tb->c_abs >= 0 ? (float)(cr - floor(cr)) : 0.5f; pl->c_ok = 0; pl->c_out = &tb->c_abs;
    }
    tb->s_next = s0 + k; tb->chain = h->chain & 1; tb->have = 1;
    {   // the tail for the next frame
        const int p = n < DMA_PRE ? n : DMA_PRE;
        for (int i = 0; i < p; i++) { tb->pre_s[i] = buf[n - p + i]; tb->pre_t[i] = (double)tt[n - p + i] + (double)t0; }
        tb->npre = p;
    }
    if (n < 16) { pl->n = 0; return 0; }
    // ---- level diagnostics, DC offset, sweep holes (from the new samples)
    const double fr_cyc = (double)k * T;                                // (the frame's span; v3's frames: ~174.6k cycles)
    const float al = (float)(fr_cyc / 174570.0);
    // (the tracker's levels are circular with the period wrap_mhz: v3's is its mean step's 8.7 MHz; here the step's own
    // alias, 11.2 MHz (two native samples, or one of the narrow codes' 11.16 MS/s), the window the values are put in)
    { static float wr = -1; if (wr < 0) wr = getenv("ARDSP_DMAWRAP") ? (float)atof(getenv("ARDSP_DMAWRAP")) : V3_FS_MHZ / 2; d->unit_mhz = wr / 65536.0f; d->wrap_mhz = wr; }
    float fr_amp = 0, fr_rip = -1;
    {
        int cl = 0, cnt = 0, dn = 0; float am = 0, si = 0, sq = 0, thr = 0.4f * d->amp; const float off = 0.25f * d->amp;
        const int c = pl->chain;
        for (int b = 0; b + 32 <= k; b += 32) {
            int weak = 0;
            for (int j = b + 5; j < b + 32; j += 10) {
                const uint16_t x = s[j]; const int I = (int8_t)(x & 0xff), Q = (int8_t)(x >> 8), ai = abs(I), aq = abs(Q);
                const float a = (ai > aq ? ai + 0.4f * aq : aq + 0.4f * ai);
                cl += (ai >= 126 || aq >= 126); am += a; cnt++; weak += a < off;
                if (x != s[j - 1] && a > thr) { si += I; sq += Q; dn++; }
            }
            // Sweep hole: as v3's six sampled stream lines (22 us) of no signal; nine (31 us) inside the broad pulses' lines
            const int64_t tb_ = t0 + (int64_t)tt[pl->npre + (narrow ? 0 : b)];
            if (weak == 3) {
                if (d->hole_run++ == 0) d->hole_t0 = narrow ? (int64_t)(tb->A + (double)(s0 + b - tb->S) * T) : tb_;
                if (d->hole_run == 16 && d->hole_qk < 8) { d->hole_qt[d->hole_qk] = d->hole_t0; d->hole_qn[d->hole_qk++] = 9; }
            } else {
                if (d->hole_run >= 11 && d->hole_run < 16 && d->hole_qk < 8) { d->hole_qt[d->hole_qk] = d->hole_t0; d->hole_qn[d->hole_qk++] = 6; }
                d->hole_run = 0;
            }
        }
        if (cnt) {
            d->amp += 0.05f * al * (am / cnt - d->amp); d->clip += 0.05f * al * (100.0f * cl / cnt - d->clip);
            d->amp_ch[c] += 0.05f * al * (am / cnt - d->amp_ch[c]);
            if (dn > 50) { float *o = d->dcx[c]; o[0] += 0.02f * al * (si / dn - o[0]); o[1] += 0.02f * al * (sq / dn - o[1]); }
            fr_amp = am / cnt;
        }
    }
    {   // C/N from the envelope ripple, I/Q balance: as v3, over windows of 15 samples about as far apart as the CPU's reads
        // (wide: every second read; narrow: the kept samples)
        int hist[64] = {0}, tot = 0; const int st = narrow ? 1 : 2, c = pl->chain;
        const float qa = d->iqbal ? d->iq_a : 0, qb = d->iqbal ? d->iq_b : 0, oi = d->dcx[c][0], oq = d->dcx[c][1];
        double sii = 0, sqq = 0, siq = 0; int sn = 0;
        for (int w0 = pl->npre; w0 + 15 * st <= n; w0 += 30 * st) {
            float s1 = 0, s2 = 0, li = 0, lq = 0, lx = 0; int zero = 0, clipd = 0;
            for (int j = 0; j < 15; j++) {
                const uint16_t x = buf[w0 + j * st]; const int ri = (int8_t)(x & 0xff), rq = (int8_t)(x >> 8);
                const float I = (float)ri - oi, Q0 = (float)rq - oq, Q = Q0 + qa * Q0 + qb * I, a = sqrtf(I * I + Q * Q);
                s1 += a; s2 += a * a; zero |= x == 0; li += I * I; lq += Q0 * Q0; lx += I * Q0;
                clipd |= (ri >= 126 || ri <= -126 || rq >= 126 || rq <= -126);
            }
            const float mean = s1 * (1.0f / 15), var = s2 * (1.0f / 15) - mean * mean;
            if (zero || mean < 4) continue;
            if (!clipd && mean > 0.6f * d->amp) { sii += li; sqq += lq; siq += lx; sn += 15; }
            int b = (int)(sqrtf(var > 0 ? var : 0) / mean * 200.0f); if (b > 63) b = 63;
            hist[b]++; tot++;
        }
        if (tot >= 20) {
            int acc = 0, b = 0;
            while (b < 63 && (acc += hist[b]) * 5 < tot) b++;
            d->ripple += 0.02f * al * (((float)b + 0.5f) / 200.0f - d->ripple); fr_rip = ((float)b + 0.5f) / 200.0f;
        }
        if (d->iqbal == 2 && sn >= 300 && sqq > 0 && sii > 0) {
            const double r = sii / sqq, x = siq / sqrt(sii * sqq);
            if (r > 0.8 && r < 1.3 && x > -0.2 && x < 0.2) {
                d->iq_r += 0.002 * al * (r - d->iq_r); d->iq_x += 0.002 * al * (x - d->iq_x);
                const double g = sqrt(d->iq_r), cc = sqrt(1.0 - d->iq_x * d->iq_x);
                d->iq_a = (float)(g / cc - 1.0); d->iq_b = (float)(-d->iq_x / cc);
            }
        }
    }
    if (d->hold_ms > 0) {   // fade hold: as v3
        if (d->amp_ref <= 0) d->amp_ref = fr_amp;
        const int bad = fr_rip > v3_hold_rip || (fr_rip < 0 && fr_amp < 0.1f * d->amp_ref);
        if (d->lev_init && bad && fr_amp < d->amp_ref * (float)pow(10.0, -v3_hold_db / 20.0)) {
            d->hold_us += fr_cyc / 400.0; pl->hold = d->hold_us <= 1000.0 * d->hold_ms; d->held_frames += (uint64_t)pl->hold;
        } else { d->hold_us = 0; if (!bad) d->amp_ref += 0.002f * al * (fr_amp - d->amp_ref); }
    } else d->amp_ref = 0;
    // ---- levels snapshot (the tracker may be moving them: ardsp_set_rxfilter), as v3
    double Sc_; int32_t Ct_; int rf_pend, nar; double rf_dl;
    for (;;) {
        const int q0 = __atomic_load_n(&d->rf_seq, __ATOMIC_ACQUIRE);
        if (q0 & 1) continue;
        Sc_ = d->Sc; Ct_ = d->Ct; nar = d->narrow;
        rf_pend = __atomic_load_n(&d->rf_gen, __ATOMIC_ACQUIRE) != __atomic_load_n(&d->rf_done, __ATOMIC_ACQUIRE);
        rf_dl = rf_pend ? d->rf_dmhz : 0;
        if (__atomic_load_n(&d->rf_seq, __ATOMIC_ACQUIRE) == q0) break;
    }
    { static int np = -1; if (np < 0) np = getenv("ARDSP_NPROFILE") ? atoi(getenv("ARDSP_NPROFILE")) != 0 : 1; nar = nar && np; }
    pl->narrow = nar;
    pl->lev_ok = d->lev_init && d->lev_good >= 60 && d->g > 0.8;
    pl->g = (float)d->g; pl->vsmooth = d->vsmooth;
    pl->qa = d->iqbal ? d->iq_a : 0; pl->qb = d->iqbal ? d->iq_b : 0;
    pl->dI = d->dc_off ? 0 : d->dcx[pl->chain][0]; pl->dQ = d->dc_off ? 0 : d->dcx[pl->chain][1];
    {   // the window each step's frequency is placed in (MHz, vt = LO - f): its top, from the sync tip with room for the
        // sync edge's overshoot; before the levels, around the window centre the tracker's boot found (Ct)
        const double G = d->g > 0.5 ? d->g : 1.8;
        double top = pl->lev_ok ? Sc_ + 1.1 * G + 0.1 : Ct_ * (double)d->unit_mhz + 0.5 * d->wrap_mhz;
        if (rf_pend) top += 0.5 * rf_dl;
        pl->wtop = (float)top;
    }
    {   // reception options: as v3
        const int wk = d->weak_assist, weak = v3_rx_weak(d);
        d->lowsnr_now = weak;
        pl->cr = v3_cr >= 0 ? v3_cr : 3;
        static float ncr_rip = -1;
        if (ncr_rip < 0) ncr_rip = (float)pow(10.0, -((getenv("ARDSP_NCR_CN") ? atof(getenv("ARDSP_NCR_CN")) : 10.5) + 3.0) / 20.0);
        if (nar && v3_cr < 0 && !(d->ripple > ncr_rip)) pl->cr = 0;
        const int l5on = v3_l5low_env ? v3_l5low_on : wk;
        pl->lowcn = (pl->cr || l5on || d->nrauto || wk) && weak;
        int l5x = l5on && pl->lowcn; d->weak_active = pl->lowcn;
        static int nl5 = -1; if (nl5 < 0) nl5 = getenv("ARDSP_NLUMA") ? atoi(getenv("ARDSP_NLUMA")) : 1;
        if (nar && (nl5 == 1 || (nl5 == 2 && weak))) l5x = 1;
        // the luma filter for the fine grid (made again when the sharpness or the choice changes)
        static float key[2][3] = {{-1, -1, -1}, {-1, -1, -1}}, tab[2][DMA_FL + 1];
        const float a5 = l5x ? v3_l5low[0] : v3_l5a, b5 = l5x ? v3_l5low[1] : v3_l5b, c5 = l5x ? v3_l5low[2] : v3_l5c;
        if (key[l5x][0] != a5 || key[l5x][1] != b5 || key[l5x][2] != c5) { dma_design(a5, b5, c5, tab[l5x]); key[l5x][0] = a5; key[l5x][1] = b5; key[l5x][2] = c5; }
        memcpy(pl->fir, tab[l5x], sizeof pl->fir);
    }
    { float t = d->recgate * d->amp; pl->a2rec = t * t; }
    pl->chroma = d->colour;
    pl->fsc = d->pal ? 4.43361875 : 3.579545;
    pl->palimg = d->pal && !d->legacy && (d->palcol & 4);
    // ---- grid bookkeeping, as v3: the output continues exactly from the frame before; after a hole in the stream the
    // missing stretch is filled with empty samples (pl->fill), so that line and field timing stay right
    const double step = 400e6 / d->fs, hf = 0.5 * step;
    const double margin = (DMA_FL + 4) * hf;                             // (the filters' reach on the fine grid)
    const double tfirst = (double)tt[0] + margin + (pl->npre ? 0 : hf), tend = (double)tt[n - 1] - margin;
    double tg = tb->gh ? tb->t_next : (double)t0 + tfirst;
    {
        const double need = ((double)t0 + tfirst - tg) / step;
        // (time gone back: the grid past the first new sample. Not the first of the pre tail: in the narrow codes its
        // span varies, 64 kept samples of a stretch of no signal are some 200 reads)
        const double need_new = ((double)t0 + (double)tt[pl->npre] - tg) / step;
        if (need > 840000.0 || need_new < -64.0) tg = (double)t0 + tfirst;
        else if (need > 1024.0) { pl->fill = (int)need - 32; tg += (double)pl->fill * step; }
    }
    int m_pre = (int)ceil(((double)t0 + tfirst - tg) / step); if (m_pre < 0) m_pre = 0; if (m_pre > 8192) m_pre = 8192;
    const double tr0 = tg + m_pre * step - (double)t0;
    int m_main = (int)floor((tend - tr0) / step) + 1; if (m_main < 0) m_main = 0; if (m_main > 8192 - m_pre) m_main = 8192 - m_pre;
    pl->m_pre = m_pre; pl->m_main = m_main; pl->tr0 = (float)tr0; pl->fstep = (float)step;
    pl->sc0 = fmod(((double)t0 + tr0) * (pl->fsc / 400.0), 1.0);          // subcarrier phase (turns) at the first output sample
    // sweep holes found above: their place in the field (ardsp_hole), with v3's rule for the broad pulses
    for (int q = 0; q < d->hole_qk; q++) {
        const int64_t ht = d->hole_qt[q];
        if (ht - d->hole_last <= 800000) continue;
        int valid = 0; float pos = 0;
        const double e = ((double)(ht - t0) - tr0) / step + (double)d->w_n + pl->fill + m_pre;
        if (d->state == ST_TRACK && d->vlock && d->line_len > 100) {
            const double ll = d->line_len;
            const int base = (d->pal ? 312 : 262); int len0 = base + (d->pub_tg & 1), len1 = 2 * base + 1 - len0;
            double p = (e - d->pub_ls) / ll + d->pub_fl;
            for (int it2 = 0; it2 < 4 && p >= len0; it2++) { p -= len0; const int t_ = len0; len0 = len1; len1 = t_; }
            if (p < 0) p += len1;
            if (p >= 0 && p < base + 1) { pos = (float)p; valid = 1; }
        }
        if (valid && pos >= 2.0f && pos < 7.0f && d->hole_qn[q] < 9) continue;
        d->hole_last = ht; d->hole_pos = e;
        d->hole_fl = pos; d->hole_valid = valid; d->hole_cnt++;
    }
    d->hole_qk = 0;
    if (d->state == ST_TRACK && d->line_len > 100) {
        const int steady = d->pll_fast == 0 && d->pll_age > 400;
        d->lt_t = (double)t0 + tr0 + (d->pub_ls - ((double)d->w_n + pl->fill + m_pre)) * step;
        d->lt_per = d->line_len * step; d->lt_fl = steady && d->vlock ? d->pub_fl : -1; d->lt_n++;
    } else d->lt_fl = -2;
    tb->t_next = tg + (m_pre + m_main) * step; tb->gh = 1;
    return m_pre + m_main;
}

// wide: the native-sample count k of each step (1 or 2) and the native samples' times.
// A read at time t (cycles) holds native sample floor(7 t / 125 + c); the reads' times are known only to a few cycles
// (the time base is a line through the frame stamps, the reads themselves wander by bus arbitration), so c is found
// from the data and followed as it wanders. Each step whose two candidate frequencies (k = 1: angle x 22.4 MHz; k = 2:
// x 11.2, on the alias nearest the step before) differ enough tells its own k against the step before's frequency
// (wrong on ~2 % of the told steps in clean picture: edges); a told k puts c in an interval (k = 2 exactly when
// frac(7 t / 125 + c) of the step's earlier read lies within 2 - r of 1, r = native samples per read). c is the
// intersection of the recent intervals, each widened by DMA_DRIFT per read for the wander; forward and backward over
// the frame, the two intersected (an interval does not count twice by being in both). Three told steps in a row that
// do not fit start afresh from the last one (a step of the timing).
#define DMA_DRIFT 0.012f
static void dma_kvote(struct ardsp_dscratch *sc, const ardsp_dplan_t *pl, int n) {
    const float *th = sc->th; const float r7 = 7.0f / 125.0f;
    uint8_t *dv = sc->dv;
    {   // told steps: k where its two candidates differ enough, against the step before's frequency (decision feedback)
        float fref = 0; int have = 0; const float P2 = V3_FS_MHZ / 2;
        dv[0] = 0;
        for (int i = 1; i < n; i++) {
            dv[i] = 0;
            if (!sc->stv[i]) { have = 0; continue; }
            const float f1 = th[i] * V3_FS_MHZ;                         // k = 1 (turns -0.5 .. 0.5: the one alias in 22.4 MHz)
            if (!have) { fref = f1; have = 1; continue; }               // (no reference: the first step after a gap)
            float f2 = th[i] * P2; f2 += P2 * floorf((fref - f2) / P2 + 0.5f);   // k = 2, nearest alias to the reference
            const float d1 = fabsf(f1 - fref), d2 = fabsf(f2 - fref);
            if (fabsf(d1 - d2) > 0.9f && (d1 < 1.6f || d2 < 1.6f)) { dv[i] = d1 < d2 ? 1 : 2; const float m = fabsf(d1 - d2) * 10.0f; sc->dm[i] = (uint8_t)(m > 255 ? 255 : m); }
            fref = d1 < d2 ? f1 : f2;
        }
    }
    float *lo_f = sc->pr, *hi_f = sc->pi;                               // (scratch: the forward pass's interval per read)
    const float c0 = pl->c_prev;
    float lo = pl->c_ok ? c0 - 0.25f : c0 - 0.5f, hi = pl->c_ok ? c0 + 0.25f : c0 + 0.5f; int conf = 0;
    lo_f[0] = lo; hi_f[0] = hi;
    for (int i = 1; i < n; i++) {
        lo -= DMA_DRIFT; hi += DMA_DRIFT;
        if (hi - lo > 1.0f) { const float m = 0.5f * (lo + hi); lo = m - 0.5f; hi = m + 0.5f; }
        if (dv[i]) {
            const float p = sc->tau[i - 1] * r7, lim = 2.0f - (sc->tau[i] - sc->tau[i - 1]) * r7;
            float a = dv[i] == 2 ? lim - p : -p, b = dv[i] == 2 ? 1.0f - p : lim - p;
            const float sh = floorf(0.5f * (lo + hi) - 0.5f * (a + b) + 0.5f); a += sh; b += sh;
            const float nl = a > lo ? a : lo, nh = b < hi ? b : hi;
            if (nl <= nh) { lo = nl; hi = nh; conf = 0; }
            else if (++conf >= 3) { lo = a; hi = b; conf = 0; }
        }
        lo_f[i] = lo; hi_f[i] = hi;
    }
    // backward, intersected with the forward pass: c per read (the middle of what both allow)
    float *cr = sc->pw;
    {
        float bl = lo, bh = hi; int bc = 0;
        for (int i = n - 1; i >= 0; i--) {
            float l = lo_f[i] > bl ? lo_f[i] : bl, hh = hi_f[i] < bh ? hi_f[i] : bh;
            if (l > hh) {                                               // (the two disagree: the shift that brings them nearest)
                const float s = floorf(0.5f * (lo_f[i] + hi_f[i]) - 0.5f * (bl + bh) + 0.5f);
                l = lo_f[i] - s > bl ? lo_f[i] - s : bl; hh = hi_f[i] - s < bh ? hi_f[i] - s : bh;
                if (l > hh) { l = hh = 0.25f * (lo_f[i] + hi_f[i] - 2 * s + bl + bh); }
            }
            cr[i] = 0.5f * (l + hh);
            if (i == 0) break;
            bl -= DMA_DRIFT; bh += DMA_DRIFT;
            if (bh - bl > 1.0f) { const float m = 0.5f * (bl + bh); bl = m - 0.5f; bh = m + 0.5f; }
            if (dv[i]) {
                const float p = sc->tau[i - 1] * r7, lim = 2.0f - (sc->tau[i] - sc->tau[i - 1]) * r7;
                float a = dv[i] == 2 ? lim - p : -p, b = dv[i] == 2 ? 1.0f - p : lim - p;
                const float sh = floorf(0.5f * (bl + bh) - 0.5f * (a + b) + 0.5f); a += sh; b += sh;
                const float nl = a > bl ? a : bl, nh = b < bh ? b : bh;
                if (nl <= nh) { bl = nl; bh = nh; bc = 0; }
                else if (++bc >= 3) { bl = a; bh = b; bc = 0; }
            }
        }
    }
    // (c for the next frame: the last read's, in absolute time)
    if (pl->c_out) { const double ca = (double)cr[n - 1] - (double)pl->t0 * (7.0 / 125.0); *pl->c_out = (float)(ca - floor(ca)); }
    // native index of every read: floor(p + c), never fewer or more native samples a step than the read rate allows
    const double r = (double)pl->T * (7.0 / 125.0); const int kmin = r < 1.001 ? 1 : (int)floor(r + 1e-3), kmax = (int)ceil(r - 1e-3) > kmin ? (int)ceil(r - 1e-3) : kmin;
    for (int i = 0; i < n; i++) {
        double x = floor((double)sc->tau[i] * (7.0 / 125.0) + (double)cr[i]);
        if (i) { if (x < sc->ph[i - 1] + kmin) x = sc->ph[i - 1] + kmin; else if (x > sc->ph[i - 1] + kmax) x = sc->ph[i - 1] + kmax; }
        sc->ph[i] = x;
    }
    // a step told clearly enough keeps its own k where c says otherwise (the read's own timing jitter, which c cannot
    // follow read by read): it moves that read's native index (and only it, so the next step's k changes the other way)
    static float told = -1; if (told < 0) told = getenv("ARDSP_DMATOLD") ? (float)atof(getenv("ARDSP_DMATOLD")) : 2.0f;
    for (int i = 1; i + 1 < n; i++) {
        if (!dv[i] || (float)sc->dm[i] < told * 10.0f) continue;
        const int k = (int)(sc->ph[i] - sc->ph[i - 1]);
        if (k == dv[i] || dv[i] < kmin || dv[i] > kmax) continue;
        const double x = sc->ph[i - 1] + dv[i];
        if (x + kmin <= sc->ph[i + 1] && x + kmax >= sc->ph[i + 1]) sc->ph[i] = x;   // (only where the next step stays possible)
    }
    sc->kk[0] = 1;
    for (int i = 1; i < n; i++) { const int kx = (int)(sc->ph[i] - sc->ph[i - 1]); sc->kk[i] = (uint8_t)(kx < 0 ? 0 : kx > 7 ? 7 : kx); }
    // the native sample's time: its index back to cycles (c taken out), plus the mean read lag
    for (int i = 0; i < n; i++) sc->tau[i] = (float)((sc->ph[i] - (double)cr[i]) * (125.0 / 7.0)) + DMA_WOFF;
}

int ardsp_dma_work(ardsp_dscratch_t *sc, const ardsp_dplan_t *pl, const uint16_t *buf, const float *tt, ardsp_smp_t *restrict out) {
    static const ardsp_smp_t none = {0, 0, 0, 0, 0, 0, 0};
    const int n = pl->n, M = pl->m_pre + pl->m_main;
    if (pl->hold || n < 16) { for (int m = 0; m < M; m++) out[m] = none; return M; }
    // ---- samples: I, Q (offsets and balance out), validity (receiver off, its recovery: as v3, in time)
    const float rate = pl->wide ? 400.0f / pl->T : 400.0f / pl->Tn;   // (MS/s of the samples)
    const int nlow = (int)lrintf(0.69f * rate), ngood = (int)lrintf(1.84f * rate), nback = (int)lrintf(0.92f * rate);
    const float a2rec = pl->a2rec, a2off = 0.5f * pl->a2rec;
    int lowrun = 0, rec = 0, good = 0;
    {
        int strong = 0; const int nn = n < 12 ? n : 12;
        for (int j = 0; j < nn; j++) { const float I = (float)(int8_t)(buf[j] & 0xff) - pl->dI, Q = (float)(int8_t)(buf[j] >> 8) - pl->dQ; strong += I * I + Q * Q > a2rec; }
        rec = a2rec > 0 && strong < 5;
    }
    for (int i = 0; i < n; i++) {
        const uint16_t x = buf[i];
        const float I = (float)(int8_t)(x & 0xff) - pl->dI, Q0 = (float)(int8_t)(x >> 8) - pl->dQ, Q = Q0 + pl->qa * Q0 + pl->qb * I;
        sc->I[i] = I; sc->Q[i] = Q; sc->tau[i] = tt[i];
        const float a2 = I * I + Q * Q; int v = 1;
        if (a2 < a2off) {
            if (++lowrun == nlow) { rec = 1; good = 0; for (int bk = 1; bk <= nback && i - bk >= 0; bk++) sc->v[i - bk] = 0; }
        } else lowrun = 0;
        if (rec) { if (a2 > a2rec) { if (++good >= ngood) rec = 0; } else good = 0; v = 0; }
        sc->v[i] = (uint8_t)v;
    }
    // ---- phase advance of each step (turns; flipped: sync tip highest, as v3)
    sc->stv[0] = 0; sc->th[0] = 0;
    for (int i = 1; i < n; i++) {
        const float re = sc->Q[i] * sc->Q[i - 1] + sc->I[i] * sc->I[i - 1], im = sc->Q[i] * sc->I[i - 1] - sc->I[i] * sc->Q[i - 1];
        sc->th[i] = atan2f(im, re) * (float)(0.5 / M_PI);
        sc->stv[i] = sc->v[i] & sc->v[i - 1] & (uint8_t)(tt[i] > tt[i - 1]);
    }
    for (int i = 0; i < n; i++) if (!sc->v[i]) sc->stv[i] = 0;
    // ---- native samples per step and the native samples' times
    if (pl->wide) dma_kvote(sc, pl, n);
    else for (int i = 0; i < n; i++) sc->kk[i] = 1;
    static int dbg = -1; static FILE *tru; static uint64_t t_n, t_bad, t_dbad, t_dn, t_kd, t_runs; static int t_run;
    if (dbg < 0) { dbg = getenv("ARDSP_DMADBG") ? atoi(getenv("ARDSP_DMADBG")) : 0; tru = getenv("ARDSP_DMATRUTH") ? fopen(getenv("ARDSP_DMATRUTH"), "rb") : NULL; }
    if (tru && pl->wide) {                                              // (test: the synthetic stream's true k of every read, rxbench RXB_TRUTH)
        for (int i = pl->npre; i < n; i++) {
            const int k = fgetc(tru); if (k == EOF) break;
            if (i == 0 || !sc->stv[i]) continue;
            t_n++; t_bad += sc->kk[i] != k; t_dbad += sc->dv[i] && sc->dv[i] != k; t_dn += sc->dv[i] != 0; t_kd += sc->dv[i] && sc->kk[i] != k; t_run = sc->kk[i] != k ? t_run + 1 : 0; if (t_run == 20) t_runs++;
        }
        if (dbg) fprintf(stderr, "dma truth: steps %llu told %.1f %% k wrong %.3f %% (told steps %.3f %%) told wrong %.3f %% runs of 20 wrong %llu\n", (unsigned long long)t_n, 100.0 * t_dn / (t_n ? t_n : 1), 100.0 * t_bad / (t_n ? t_n : 1), 100.0 * t_kd / (t_dn ? t_dn : 1), 100.0 * t_dbad / (t_dn ? t_dn : 1), (unsigned long long)t_runs);
    }
    if (dbg) {
        int hk[8] = {0}, agree = 0, dis = 0, nv = 0;
        for (int i = 1; i < n; i++) { if (!sc->stv[i]) continue; nv++; hk[sc->kk[i] & 7]++; if (pl->wide && sc->dv[i]) { if (sc->dv[i] == sc->kk[i]) agree++; else dis++; } }
        fprintf(stderr, "dma: n %d wide %d T %.3f Tn %.3f valid %d k0 %d k1 %d k2 %d k3+ %d vote agree %d dis %d wtop %.2f lev %d\n", n, pl->wide, pl->T, pl->Tn, nv, hk[0], hk[1], hk[2], hk[3] + hk[4] + hk[5] + hk[6] + hk[7], agree, dis, pl->wtop, pl->lev_ok);
    }
    // ---- frequency of each step on its own alias, inside the window [wtop - P, wtop) (P = the alias, MHz)
    const float wtop = pl->wtop;
    for (int i = 1; i < n; i++) {
        if (!sc->stv[i] || !sc->kk[i]) { sc->stv[i] = 0; sc->f[i] = 0; continue; }
        const float dur = sc->tau[i] - sc->tau[i - 1];
        if (dur <= 1.0f || dur > 80.0f) { sc->stv[i] = 0; sc->f[i] = 0; continue; }
        const float P = 400.0f / dur;                                   // (k = 1: 22.4 MHz; k = 2: 11.2; narrow: ~11.16)
        const float Pw = pl->wide && sc->kk[i] == 1 ? P : P;            // (window as wide as the alias)
        float x = sc->th[i] * P;
        x -= Pw * floorf((x - (wtop - Pw)) / Pw);
        sc->f[i] = x;
    }
    // click repair (ARDSP_CR=3, as v3 pass 3b): a step far from the median of the steps around it takes the alias nearest it
    if (pl->lowcn && pl->cr >= 3) {
        for (int q = 1; q < n; q++) {
            if (!sc->stv[q]) continue;
            float v[4]; int nv = 0;
            if (q - 2 >= 1 && sc->stv[q - 2]) v[nv++] = sc->f[q - 2];
            if (q - 1 >= 1 && sc->stv[q - 1]) v[nv++] = sc->f[q - 1];
            if (q + 1 < n && sc->stv[q + 1]) v[nv++] = sc->f[q + 1];
            if (q + 2 < n && sc->stv[q + 2]) v[nv++] = sc->f[q + 2];
            if (nv < 2) continue;
            const float P = 400.0f / (sc->tau[q] - sc->tau[q - 1]), x = sc->f[q], bg = v3_cr_big * P;
            int far = 0; for (int a_ = 0; a_ < nv; a_++) far |= fabsf(x - v[a_]) > bg;
            if (!far) continue;
            for (int a_ = 1; a_ < nv; a_++) { const float t = v[a_]; int b_ = a_ - 1; while (b_ >= 0 && v[b_] > t) { v[b_ + 1] = v[b_]; b_--; } v[b_ + 1] = t; }
            const float pr = nv & 1 ? v[nv >> 1] : 0.5f * (v[(nv >> 1) - 1] + v[nv >> 1]), dv_ = x - pr;
            if (fabsf(dv_) <= bg) continue;
            const float alt = x - P * floorf(dv_ / P + 0.5f);
            if (fabsf(alt - pr) < v3_cr_near * P) sc->f[q] = alt;
        }
    }
    // ---- phase (turns) at the native sample times, restarted after every invalid step
    for (int i = 0; i < n; i++) sc->ph[i] = i && sc->stv[i] ? sc->ph[i - 1] + (double)sc->f[i] * (double)(sc->tau[i] - sc->tau[i - 1]) * (1.0 / 400.0) : 0;
    // ---- fine grid (twice the output rate): fine sample j is the mean frequency over [u_j - h, u_j + h), u_j = tr0 + (j - J0) h
    const float h = 0.5f * pl->fstep; const int J0 = DMA_FL + 4, NF = 2 * (M - pl->m_pre) + 2 * J0 + 1;
    if (NF > 2 * 8192 + 64) return 0;
    {
        int i = 1;
        double pa = 0; int va = 0;                                       // phase at the bin's left edge, valid
        for (int j = 0; j <= NF; j++) {
            const float b = pl->tr0 + ((float)(j - J0) - 0.5f) * h;     // (edge between fine j-1 and j)
            while (i < n - 1 && sc->tau[i] <= b) i++;
            // b in [tau[i-1], tau[i]) when i is in range
            int vb = 0; double pb = 0;
            if (b >= sc->tau[i - 1] && b < sc->tau[i] && sc->stv[i]) { vb = 1; pb = sc->ph[i - 1] + (double)sc->f[i] * (double)(b - sc->tau[i - 1]) * (1.0 / 400.0); }
            if (j > 0) {
                // valid when both edges are and no invalid step lies between them (the phase is restarted there)
                int run_ok = va && vb;
                if (run_ok) { for (int q = i; q > 0 && sc->tau[q - 1] > b - 2 * h; q--) if (!sc->stv[q]) { run_ok = 0; break; } }
                sc->g[j - 1] = run_ok ? (float)((pb - pa) * 400.0 / (double)h) : 0; sc->gv[j - 1] = (uint8_t)run_ok;
            }
            pa = pb; va = vb;
        }
    }
    // ---- tracking path (357 ns: trapezoid over six fine periods), chroma products (prefix sums), output
    const float *fir = pl->fir;
    const double kf = pl->fsc * h / 400.0;                               // subcarrier turns per fine sample
    const double sc0 = pl->sc0 - kf * J0;                                // (at fine sample 0)
    const float gcomp = (float)(1.0 / (sin(M_PI * pl->fsc * 2 * h / 400.0) / (M_PI * pl->fsc * 2 * h / 400.0)));
    float *pr = sc->pr, *pi_ = sc->pi, *pw = sc->pw, *pe = sc->pe, *pt = sc->pt;
    pr[0] = pi_[0] = pw[0] = pe[0] = 0;
    for (int j = 0; j < NF; j++) {
        // tracking value at fine j (trapezoid, all seven valid)
        float tv = 0; int ok7 = j >= 3 && j + 3 < NF;
        if (ok7) for (int q = -3; q <= 3; q++) ok7 &= sc->gv[j + q];
        if (ok7) tv = (0.5f * (sc->g[j - 3] + sc->g[j + 3]) + sc->g[j - 2] + sc->g[j - 1] + sc->g[j] + sc->g[j + 1] + sc->g[j + 2]) * (1.0f / 6.0f);
        pt[j] = ok7 ? tv : sc->g[j];
        float ar = 0, ai = 0, aw = 0, ae = 0;
        if (pl->chroma && ok7) {
            const double ph = sc0 + kf * j; const unsigned ix = (unsigned)(int64_t)floor((ph - floor(ph)) * 1024.0) & 1023u;
            const float hp = (sc->g[j] - tv) * gcomp;
            ar = hp * CL[ix]; ai = -hp * CL[(ix - 256) & 1023]; aw = 1; ae = hp * hp;
        }
        pr[j + 1] = pr[j] + ar; pi_[j + 1] = pi_[j] + ai; pw[j + 1] = pw[j] + aw; pe[j + 1] = pe[j] + ae;
    }
    for (int m = 0; m < pl->m_pre; m++) out[m] = none;
    double ps = 0; unsigned pc = 0;
    for (int m = pl->m_pre; m < M; m++) {
        const int j = J0 + 2 * (m - pl->m_pre);
        ardsp_smp_t *o = &out[m];
        int okc = sc->gv[j] && sc->gv[j - 1] && sc->gv[j + 1];
        if (!okc) { *o = none; o->ps = (float)ps; o->pc = (uint16_t)pc; continue; }
        o->vt = pt[j];
        int all = 1; for (int q = -DMA_FL; q <= DMA_FL; q++) all &= sc->gv[j + q];
        if (pl->vsmooth == 2 && all) {
            float y = fir[0] * sc->g[j];
            for (int q = 1; q <= DMA_FL; q++) y += fir[q] * (sc->g[j - q] + sc->g[j + q]);
            o->vv = y;
        } else o->vv = pl->vsmooth ? 0.25f * (sc->g[j - 1] + sc->g[j + 1]) + 0.5f * sc->g[j] : sc->g[j];
        o->cu = o->cv = 0;
        if (pl->chroma) {
            const int lo = j - 8 < 0 ? 0 : j - 8, hi = j + 9 > NF ? NF : j + 9;
            const int w = (int)(pw[hi] - pw[lo]);
            if (w >= 8) {
                const float sr = pr[hi] - pr[lo], si = pi_[hi] - pi_[lo], en = pe[hi] - pe[lo];
                float gate = ((sr * sr + si * si) / ((float)w * en + 1e-9f) - 0.2f) * 6.67f;
                gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
                o->cu = sr / (float)w * gate; o->cv = si / (float)w * gate;
            }
        }
        ps += o->vt; pc++;
        o->ps = (float)ps; o->pc = (uint16_t)pc; o->ok = 1;
    }
    return M;
}

// single-threaded convenience wrapper (file replay)
int ardsp_frame_dma(ardsp_t *d, ardsp_tbd_t *tb, const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_smp_t *out, int cap) {
    static ardsp_dscratch_t *sc; static ardsp_dplan_t pl; static uint16_t buf[DMA_MAXS]; static float tt[DMA_MAXS];
    if (!sc) sc = ardsp_dma_scratch_new();
    if (!sc || !ardsp_dma_plan(d, tb, h, s, &pl, buf, tt, DMA_MAXS)) return 0;
    (void)cap;
    for (int left = pl.fill; left > 0; ) {
        static ardsp_smp_t empty[4096];
        const int k = left > 4096 ? 4096 : left;
        ardsp_push_block(d, empty, k); left -= k;
    }
    return ardsp_dma_work(sc, &pl, buf, tt, out);
}
