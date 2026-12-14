// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention. Included at the end of aaf.c (its statics are used here).
//
// The pair stream: both antennas read at once (a prototype; the radio's side is being built, the frame format is the
// one aaf.h describes). Each pair is A's sample and B's of the same native instant, on a uniform grid of G radio
// cycles (36: 11.1 M pairs/s; 32: 12.5; 52: 7.7, the stock bus). The two are combined into one sample a pair and the
// decoder's own stages run on that stream:
//
//   pairs (int8 A I Q, B I Q) --combine--> one sample (int8 I Q) --phase--> P (65536 a turn)
//     --steps--> A (each step's video level, its turn chosen next to the median of the rates around it)
//     --slots--> the 24-cycle slot rows the rest of the decoder takes (tracker, luma, colour, sound): unchanged.
//
// Combining (bandwidth/reports/9_fusion_schemes_simulation.md, scheme S2): per block of about 8 us the 2 x 2
// covariance of the pairs (each chain divided by its gain, so both have the same noise), smoothed over 32 us, its
// principal eigenvector the weights (MRC when the noise is equal), turned from block to block so that the output's
// phase does not step (the turn that makes the old weights and the new agree through the covariance), scaled so that
// the output is 90 counts rms. Causal: the pairs of block k + 1 take weights that go in a straight line from those
// of block k - 1 to those of block k (16 pairs a step), so nothing waits for data still to come.
// Integer: the kernel works on the pairs as they are (4 bytes: one dot-product group of the A55's SDOT), weights Q11
// in 16-bit, the products in 32-bit; the covariance sums are exact integers. The estimator itself is a few dozen
// floating point operations a block (125 000 blocks a second), in plain C shared by both builds.
//
// The pairs must be simultaneous. A pair stream whose B reads lag A's (seen in the narrow fusion of 2026-12-06:
// 1 - 8 reads) decorrelates the two: the coherence |rho| falls below what the two chains' own C/N (each from its
// envelope, M2M4) says it must be. Then the combining is not used: the decoder takes the chain with the better C/N
// alone (pf_fallbacks counts it), and goes back when the coherence is there again.
//
// The grid against the receiver's native samples (22.4 MS/s, 125 bins of 1/7 cycle each): a pair holds native sample
// floor((pos + phi) / 125), pos its place from the stamps. phi is not in the stamps; it is found from the signal
// (as the mode 59 timeline's tl_acquire): the steps of k_hi native samples (G = 36: every 62nd step is 3 long, the
// others 2) fit the signal's rate only at the right phi.

#define PF_LEVEL 8
#define PF_CH 16                         // pairs a chunk: one set of weights (and one SDOT group of 4 pairs x 4)
#define PF_MAXN 4096                     // pairs a unit at most
#define PF_HMAX 24                       // samples carried from unit to unit (the steps and slots still open)
#define PF_W (PF_MAXN + PF_HMAX + 16)
#define PF_QW 11                         // the weights' fraction bits
#define PF_WMAX 8159                     // |weight| at most (the SDOT split: 7-bit high part)
#define PF_AMP 90.0                      // the combined sample's rms (counts), as the radio's gain control holds a read
#define PF_TAU 32e-6                     // the estimator's memory
#define PF_KMAX 5                        // longer steps are holes: the rate before them held

typedef struct pf {
    int G, N, nch, bch;                  // cycles a pair; pairs a unit; chunks a unit; chunks a block
    double alpha;                        // smoothing per block
    // the estimator
    int64_t bs[4]; int bcn;              // the block's raw sums so far (this unit's gains): Saa, Sbb, 2 Re, 2 Im of a b*
    double ba[4]; int bn;                // the block's sums, each chain divided by its gain; pairs in it
    double R[4]; int r_ok;               // smoothed covariance a pair (equalised): Raa, Rbb, Re Rab, Im Rab
    double vp[4]; int v_ok;              // the weights' direction last block (vA re, im, vB re, im)
    int32_t T0[4], T1[4];                // the integer weights (Q11, as the kernel takes them: z = conj(wA) a + conj(wB) b) at the block's start and end
    int64_t dsum[4], dn; int16_t dc[4];  // each chain's zero (I, Q; Q4): sums over every 4th chunk, about 256 units kept
    int64_t ua, ub;                      // the unit's |a|^2, |b|^2 (each chain's amplitude for the gain control)
    double ga, gb;                       // this unit's gains (linear)
    int sel;                             // the chain taken alone (selection, fallback)
    double e_r0, e_rl, e_sa, e_sb, e_dl, e_sm; int e_n, fb_on, fb_cnt;   // coherence at lag 0 and +-1 pair, each chain's C/N (linear), smoothed; the lags' difference and sum, smoothed; fallback
    uint64_t blocks;
    // the timeline
    int started; uint32_t seq, m32; uint64_t m64; int64_t pos;   // pos: where the next unit's first pair is expected (bins)
    int phi, phi_ok, stale, dr_n; int64_t dr_c[5];
    // samples: those carried from the unit before, then the unit's
    int nh;
    int16_t P[PF_W] AL16; int64_t sp[PF_W];     // phase, place (bins)
    int16_t A[PF_W] AL16, r0[PF_W] AL16; uint8_t kq[PF_W];   // per step (sample j -> j + 1): video level, its rate (first pass), native samples
    int8_t z[2 * PF_W] AL16;             // the unit's combined samples
    // the slots
    int64_t nb; int jb, e_ok; int32_t eb;  // the next slot boundary (slot count) and the sample at or before the last one, its interpolation part
    int16_t sl[72 * 64 + 72]; int nsl;
    int16_t *wt[3][PF_KMAX + 1][PF_KMAX + 1][PF_KMAX + 1];  // boundary weights per (set, step before, step, step after): Q14 x 3 per bin of the step
    int16_t *atab;                       // the reference's phase table (the combined stream has no zero and no I / Q balance to take off)
    int8_t env[2 * U]; int nenv;         // combined samples for the envelope figures (dc_take's unit of 2016)
} pf_t;

static void pf_free(aaf_t *d) {
    pf_t *f = d->pf; if (!f) return;
    for (int s = 0; s < 3; s++) for (int a = 0; a <= PF_KMAX; a++) for (int b = 0; b <= PF_KMAX; b++) for (int c = 0; c <= PF_KMAX; c++) free(f->wt[s][a][b][c]);
    free(f->atab); free(f); d->pf = NULL;
}
// a new stream: the grid's phase and the combining afresh (the tables stay)
static void pf_reset(aaf_t *d) {
    pf_t *f = d->pf; if (!f) return;
    f->started = 0; f->phi_ok = 0; f->r_ok = 0; f->v_ok = 0; f->bcn = 0; f->bn = 0; f->nh = 0; f->e_ok = 0; f->nsl = 0; f->nenv = 0; f->fb_on = 0; f->fb_cnt = 0; f->e_n = 0;
    memset(f->bs, 0, sizeof f->bs); memset(f->ba, 0, sizeof f->ba);
    for (int k = 0; k < 4; k++) f->T0[k] = f->T1[k] = k ? 0 : 1 << PF_QW;   // (until the first block: chain A as it is)
    d->pf_live = 0;
}
void aaf_set_fusion(aaf_t *d, int mode) { d->pf_mode = mode < 0 || mode > 3 ? 0 : mode; }

// ---------------------------------------------------------------- combining
// z = conj(wA) a + conj(wB) b - the chains' zero, Q11, rounded, held to int8. Bytes of -128 are taken as -127 (so a
// byte's negative is one too: the Im sum below). The chunk's covariance sums go into s: |a|^2, |b|^2, 2 Re(a b*), 2 Im(a b*).
static inline void pf_kq(const int32_t *W, const int16_t *dc, int32_t *KI, int32_t *KQ) {
    *KI = (W[0] * dc[0] + W[1] * dc[1] + W[2] * dc[2] + W[3] * dc[3] + 8) >> 4;
    *KQ = (-W[1] * dc[0] + W[0] * dc[1] - W[3] * dc[2] + W[2] * dc[3] + 8) >> 4;
}
static inline int pf_c8(int v) { return v < -127 ? -127 : v; }
static inline int8_t pf_s8(int32_t v) { return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v); }
static void pf_fuse_c(const uint8_t *s, const int32_t *W, const int16_t *dc, int8_t *z, int64_t *sum) {
    int32_t KI, KQ; pf_kq(W, dc, &KI, &KQ);
    int64_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int i = 0; i < PF_CH; i++) {
        const int aI = pf_c8((int8_t)s[4 * i]), aQ = pf_c8((int8_t)s[4 * i + 1]), bI = pf_c8((int8_t)s[4 * i + 2]), bQ = pf_c8((int8_t)s[4 * i + 3]);
        const int32_t zi = W[0] * aI + W[1] * aQ + W[2] * bI + W[3] * bQ - KI, zq = -W[1] * aI + W[0] * aQ - W[3] * bI + W[2] * bQ - KQ;
        z[2 * i] = pf_s8((zi + (1 << (PF_QW - 1))) >> PF_QW); z[2 * i + 1] = pf_s8((zq + (1 << (PF_QW - 1))) >> PF_QW);
        s0 += aI * aI + aQ * aQ; s1 += bI * bI + bQ * bQ; s2 += 2 * (aI * bI + aQ * bQ); s3 += 2 * (aQ * bI - aI * bQ);
    }
    sum[0] += s0; sum[1] += s1; sum[2] += s2; sum[3] += s3;
}
#if defined(AAF_NEON) && defined(__ARM_FEATURE_DOTPROD)
#define PF_SDOT 1
// The same with SDOT: a pair's 4 bytes are one dot-product group, so z's I for 4 pairs is one SDOT on the weights
// (wAr, wAi, wBr, wBi) - twice, the weights' high 7 bits and low 6 (the bytes are 8-bit) - and Q one more pair of
// them on (-wAi, wAr, -wBi, wBr). The covariance from the same groups: |a|^2 against the pair masked to A's bytes,
// 2 Re(a b*) against the pair with its halves swapped, 2 Im(a b*) against (-bQ, bI, aQ, -aI).
static inline uint32_t pf_pk(int a, int b, int c, int e) { return (uint32_t)(uint8_t)a | (uint32_t)(uint8_t)b << 8 | (uint32_t)(uint8_t)c << 16 | (uint32_t)(uint8_t)e << 24; }
static inline int pf_lo6(int w) { return ((w + 32) & 63) - 32; }
static void pf_fuse_neon(const uint8_t *s, const int32_t *W, const int16_t *dc, int8_t *z, int64_t *sum) {
    int32_t KI, KQ; pf_kq(W, dc, &KI, &KQ);
    const int wi[4] = {W[0], W[1], W[2], W[3]}, wq[4] = {-W[1], W[0], -W[3], W[2]};
    int hi[4], lo[4], hq[4], lq[4];
    for (int k = 0; k < 4; k++) { lo[k] = pf_lo6(wi[k]); hi[k] = (wi[k] - lo[k]) >> 6; lq[k] = pf_lo6(wq[k]); hq[k] = (wq[k] - lq[k]) >> 6; }
    const int8x16_t WIh = vreinterpretq_s8_u32(vdupq_n_u32(pf_pk(hi[0], hi[1], hi[2], hi[3]))), WIl = vreinterpretq_s8_u32(vdupq_n_u32(pf_pk(lo[0], lo[1], lo[2], lo[3])));
    const int8x16_t WQh = vreinterpretq_s8_u32(vdupq_n_u32(pf_pk(hq[0], hq[1], hq[2], hq[3]))), WQl = vreinterpretq_s8_u32(vdupq_n_u32(pf_pk(lq[0], lq[1], lq[2], lq[3])));
    const int32x4_t vKI = vdupq_n_s32(KI), vKQ = vdupq_n_s32(KQ), z0 = vdupq_n_s32(0);
    const int8x16_t m127 = vdupq_n_s8(-127), mA = vreinterpretq_s8_u32(vdupq_n_u32(0x0000ffffu)), mB = vreinterpretq_s8_u32(vdupq_n_u32(0xffff0000u)), sg = vreinterpretq_s8_u32(vdupq_n_u32(pf_pk(-1, 1, 1, -1)));
    static const uint8_t ix[16] = {3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12};
    const uint8x16_t vix = vld1q_u8(ix);
    int32x4_t ca = z0, cb = z0, cr = z0, ci = z0; int16x8_t oi[2], oq[2];
#pragma GCC unroll 4
    for (int k = 0; k < 4; k++) {
        const int8x16_t v = vmaxq_s8(vld1q_s8((const int8_t *)s + 16 * k), m127);
        int32x4_t ai = vshlq_n_s32(vdotq_s32(z0, v, WIh), 6), aq = vshlq_n_s32(vdotq_s32(z0, v, WQh), 6);
        ai = vrshrq_n_s32(vsubq_s32(vdotq_s32(ai, v, WIl), vKI), PF_QW); aq = vrshrq_n_s32(vsubq_s32(vdotq_s32(aq, v, WQl), vKQ), PF_QW);
        ca = vdotq_s32(ca, v, vandq_s8(v, mA)); cb = vdotq_s32(cb, v, vandq_s8(v, mB));
        cr = vdotq_s32(cr, v, vreinterpretq_s8_u16(vrev32q_u16(vreinterpretq_u16_s8(v))));
        ci = vdotq_s32(ci, v, vmulq_s8(vqtbl1q_s8(v, vix), sg));
        const int16x4_t ni = vqmovn_s32(ai), nq = vqmovn_s32(aq);
        if (k & 1) { oi[k >> 1] = vcombine_s16(vget_low_s16(oi[k >> 1]), ni); oq[k >> 1] = vcombine_s16(vget_low_s16(oq[k >> 1]), nq); }
        else { oi[k >> 1] = vcombine_s16(ni, ni); oq[k >> 1] = vcombine_s16(nq, nq); }
    }
    int8x16x2_t o; o.val[0] = vcombine_s8(vqmovn_s16(oi[0]), vqmovn_s16(oi[1])); o.val[1] = vcombine_s8(vqmovn_s16(oq[0]), vqmovn_s16(oq[1]));
    vst2q_s8(z, o);
    sum[0] += vaddvq_s32(ca); sum[1] += vaddvq_s32(cb); sum[2] += vaddvq_s32(cr); sum[3] += vaddvq_s32(ci);
}
#endif

// complex helpers for the estimator (double: a block's few dozen operations)
static void pf_target(pf_t *f, int mode, int32_t *T) {
    double vr[4];
    const double Raa = f->R[0], Rbb = f->R[1], xr = f->R[2], xi = f->R[3];
    int ch = mode == 1 ? 0 : mode == 2 ? 1 : -1;
    if (mode == 3 || f->fb_on) {                               // one chain: the better one (2 dB apart to change)
        const double qa = f->fb_on ? f->e_sa : Raa, qb = f->fb_on ? f->e_sb : Rbb;
        if (f->sel == 0 && qb > 1.585 * qa) f->sel = 1; else if (f->sel == 1 && qa > 1.585 * qb) f->sel = 0;
        ch = f->sel;
    }
    if (ch >= 0 || !f->r_ok) {
        if (ch < 0) ch = 0;
        vr[0] = ch ? 0 : 1; vr[1] = 0; vr[2] = ch ? 1 : 0; vr[3] = 0;
    } else {                                                   // the principal eigenvector of R
        const double h = 0.5 * (Raa - Rbb), lam = 0.5 * (Raa + Rbb) + sqrt(h * h + xr * xr + xi * xi);
        const double a0r = xr, a0i = xi, a1 = lam - Raa;           // (R - lam) v = 0, first row: v = (Rab, lam - Raa)
        const double b0 = lam - Rbb, b1r = xr, b1i = -xi;          // second row: v = (lam - Rbb, conj(Rab))
        const double na = a0r * a0r + a0i * a0i + a1 * a1, nb = b0 * b0 + b1r * b1r + b1i * b1i;
        if (na >= nb) { const double s = na > 0 ? 1 / sqrt(na) : 0; vr[0] = a0r * s; vr[1] = a0i * s; vr[2] = a1 * s; vr[3] = 0; }
        else { const double s = nb > 0 ? 1 / sqrt(nb) : 0; vr[0] = b0 * s; vr[1] = 0; vr[2] = b1r * s; vr[3] = b1i * s; }
        if (na <= 0 && nb <= 0) { vr[0] = 1; vr[1] = vr[2] = vr[3] = 0; }
    }
    if (f->v_ok) {                                             // the turn that makes the old and new weights agree through R: c = vp^H R v
        const double ur = Raa * vr[0] + xr * vr[2] - xi * vr[3], ui = Raa * vr[1] + xr * vr[3] + xi * vr[2];   // (R v): first row Raa vA + Rab vB
        const double wr = xr * vr[0] + xi * vr[1] + Rbb * vr[2], wi = xr * vr[1] - xi * vr[0] + Rbb * vr[3];   // second row conj(Rab) vA + Rbb vB
        double cr = f->vp[0] * ur + f->vp[1] * ui + f->vp[2] * wr + f->vp[3] * wi, ci = f->vp[0] * ui - f->vp[1] * ur + f->vp[2] * wi - f->vp[3] * wr;
        if (!f->r_ok) { cr = f->vp[0] * vr[0] + f->vp[1] * vr[1] + f->vp[2] * vr[2] + f->vp[3] * vr[3]; ci = f->vp[0] * vr[1] - f->vp[1] * vr[0] + f->vp[2] * vr[3] - f->vp[3] * vr[2]; }
        const double m = sqrt(cr * cr + ci * ci);
        if (m > 0) { const double c = cr / m, s = -ci / m; for (int k = 0; k < 4; k += 2) { const double r = vr[k] * c - vr[k + 1] * s, i = vr[k] * s + vr[k + 1] * c; vr[k] = r; vr[k + 1] = i; } }
    }
    memcpy(f->vp, vr, sizeof vr); f->v_ok = 1;
    // the output's power a pair: v^H R v; scaled to PF_AMP rms, each chain's weight divided by its gain
    double p = Raa * (vr[0] * vr[0] + vr[1] * vr[1]) + Rbb * (vr[2] * vr[2] + vr[3] * vr[3]) + 2 * ((vr[0] * vr[2] + vr[1] * vr[3]) * xr + (vr[1] * vr[2] - vr[0] * vr[3]) * xi);
    if (!(p > 1e-6)) p = Raa + Rbb > 1e-6 ? 0.5 * (Raa + Rbb) : 8100.0;
    const double sc = PF_AMP / sqrt(p) * (double)(1 << PF_QW), ka = sc / f->ga, kb = sc / f->gb;
    const double w[4] = {vr[0] * ka, vr[1] * ka, vr[2] * kb, vr[3] * kb};
    for (int k = 0; k < 4; k++) { long q = lrint(w[k]); T[k] = (int32_t)(q > PF_WMAX ? PF_WMAX : q < -PF_WMAX ? -PF_WMAX : q); }
}
// a block is complete: its covariance into the smoothed one, new weights
static void pf_block(aaf_t *d, pf_t *f) {
    if (f->bn <= 0) return;
    const double n = f->bn;
    for (int k = 0; k < 4; k++) { const double v = f->ba[k] / n * (k >= 2 ? 0.5 : 1.0); f->R[k] = f->r_ok ? f->alpha * f->R[k] + (1 - f->alpha) * v : v; }
    f->r_ok = 1; f->blocks++;
    memcpy(f->T0, f->T1, sizeof f->T0); pf_target(f, d->pf_mode, f->T1);
    memset(f->ba, 0, sizeof f->ba); f->bn = 0;
    const double wa = f->vp[0] * f->vp[0] + f->vp[1] * f->vp[1];
    d->st.pf_wa += 0.05 * (wa - d->st.pf_wa); d->st.pf_blocks = f->blocks;
}
// raw sums of this unit's gains into the block's equalised ones
static inline void pf_bflush(pf_t *f) {
    if (!f->bcn) return;
    f->ua += f->bs[0]; f->ub += f->bs[1];
    f->ba[0] += (double)f->bs[0] / (f->ga * f->ga); f->ba[1] += (double)f->bs[1] / (f->gb * f->gb);
    f->ba[2] += (double)f->bs[2] / (f->ga * f->gb); f->ba[3] += (double)f->bs[3] / (f->ga * f->gb);
    f->bn += f->bcn * PF_CH; f->bcn = 0; memset(f->bs, 0, sizeof f->bs);
}
// The pairs simultaneous? On the first 32 pairs of every 4th block: the coherence at lag 0 and at +-1 pair, and each
// chain's C/N by M2M4 (signal power sqrt(2 m2^2 - m4) for a constant envelope in Gaussian noise). With equal C/N per
// chain c, simultaneous pairs have |rho|^2 = c_a c_b / ((1 + c_a)(1 + c_b)); far less is not simultaneous.
static void pf_lagtest(aaf_t *d, pf_t *f, const uint8_t *s) {
    double c0r = 0, c0i = 0, cpr = 0, cpi = 0, cmr = 0, cmi = 0, pa = 0, pb = 0, qa = 0, qb = 0;
    for (int i = 0; i < 32; i++) {
        const double aI = (int8_t)s[4 * i], aQ = (int8_t)s[4 * i + 1], bI = (int8_t)s[4 * i + 2], bQ = (int8_t)s[4 * i + 3], ea = aI * aI + aQ * aQ, eb = bI * bI + bQ * bQ;
        c0r += aI * bI + aQ * bQ; c0i += aQ * bI - aI * bQ; pa += ea; pb += eb; qa += ea * ea; qb += eb * eb;
        if (i < 31) {
            const double nI = (int8_t)s[4 * i + 6], nQ = (int8_t)s[4 * i + 7], mI = (int8_t)s[4 * i + 4], mQ = (int8_t)s[4 * i + 5];
            cpr += aI * nI + aQ * nQ; cpi += aQ * nI - aI * nQ; cmr += mI * bI + mQ * bQ; cmi += mQ * bI - mI * bQ;
        }
    }
    if (pa <= 0 || pb <= 0) return;
    const double r0 = (c0r * c0r + c0i * c0i) / (pa * pb), rl = fmax(cpr * cpr + cpi * cpi, cmr * cmr + cmi * cmi) / (pa * pb) * (32.0 / 31.0) * (32.0 / 31.0);
    const double ma = pa / 32, mb = pb / 32, sa2 = 2 * ma * ma - qa / 32, sb2 = 2 * mb * mb - qb / 32;
    const double Sa = sa2 > 0 ? sqrt(sa2) : 0, Sb = sb2 > 0 ? sqrt(sb2) : 0, ca = Sa / fmax(ma - Sa, 1e-3 * ma), cb = Sb / fmax(mb - Sb, 1e-3 * mb);
    const double k = f->e_n < 8 ? 1.0 / (f->e_n + 1) : 0.125, ca_ = fmin(ca, 1e4), cb_ = fmin(cb, 1e4);
    f->e_r0 += k * (r0 - f->e_r0); f->e_rl += k * (rl - f->e_rl); f->e_sa += k * (ca_ - f->e_sa); f->e_sb += k * (cb_ - f->e_sb); f->e_n++;
    // The evidence: the neighbour lag's coherence less lag 0's, over their sum, each test weighted by how coherent it is.
    // Simultaneous pairs: lag 0 is the best wherever the picture changes within the 32 pairs (under 0), on a flat
    // picture the lags are alike (0: no evidence either way, and there a lag does no harm: the weights take the turn);
    // a chain in a fade or noise alone weighs little. Pairs a pair or so apart: over 0. (The coherence the chains' own
    // C/N predict was tried first: its M2M4 figures from 32 pairs went wrong under slow fading - false alarms.)
    // (smoothed over 32 tests, 1.1 ms at G = 36: one chain weak, a test's figures are noisy, and 8 gave false alarms)
    f->e_dl += 0.03125 * ((rl - r0) - f->e_dl); f->e_sm += 0.03125 * ((rl + r0) - f->e_sm);
    if (f->e_n >= 32 && d->pf_mode == 0 && f->e_sm > 0.05) {
        const double ev = f->e_dl / f->e_sm;
        if (!f->fb_on && ev > 0.04) { if (++f->fb_cnt >= 8) { f->fb_on = 1; f->fb_cnt = 0; d->st.pf_fallbacks++; f->sel = f->e_sb > f->e_sa; } }
        else if (f->fb_on && ev < -0.03) { if (++f->fb_cnt >= 16) { f->fb_on = 0; f->fb_cnt = 0; } }
        else f->fb_cnt = 0;
        d->st.pf_lag_ev = ev;
    }
    d->st.pf_rho = sqrt(fmax(f->e_r0, 0)); d->st.pf_rho_lag = sqrt(fmax(f->e_rl, 0)); d->st.pf_fallback = f->fb_on;
    d->st.pf_snr_a = 10 * log10(fmax(f->e_sa, 1e-3)); d->st.pf_snr_b = 10 * log10(fmax(f->e_sb, 1e-3));
}
// a unit's pairs, chunk by chunk, block by block: combined samples into f->z
static void pf_fuse_unit(aaf_t *d, pf_t *f, const uint8_t *s) {
    int64_t dt[4] = {0, 0, 0, 0}; f->ua = f->ub = 0;
    for (int c = 0; c < f->nch; c++, s += 4 * PF_CH) {
        const int cb = f->bcn + f->bn / PF_CH;                  // (the chunk's place in its block)
        if (!(c & 3)) for (int i = 0; i < PF_CH; i++) for (int k = 0; k < 4; k++) dt[k] += pf_c8((int8_t)s[4 * i + k]);
        if (cb == 0 && (f->blocks & 3) == 0 && c + 2 <= f->nch) pf_lagtest(d, f, s);   // (a block's first chunk, one block in 4: are the pairs simultaneous)
        int32_t W[4];
        for (int k = 0; k < 4; k++) W[k] = f->T0[k] + (int32_t)(((int64_t)(f->T1[k] - f->T0[k]) * (2 * cb + 1)) / (2 * f->bch));
#ifdef PF_SDOT
        if (!d->ref) pf_fuse_neon(s, W, f->dc, f->z + 2 * PF_CH * c, f->bs); else
#endif
        pf_fuse_c(s, W, f->dc, f->z + 2 * PF_CH * c, f->bs);
        f->bcn++;
        if (cb == f->bch - 1) { pf_bflush(f); pf_block(d, f); }
    }
    pf_bflush(f);                                               // (the gains may change with the next unit)
    // the chains' zero for the next unit: means over the pairs looked at (a quarter), the last 256 units' worth
    const int64_t np = (int64_t)((f->nch + 3) / 4) * PF_CH;
    for (int k = 0; k < 4; k++) { if (f->dn >= 256 * np) f->dsum[k] -= f->dsum[k] / 256; f->dsum[k] += dt[k]; }
    if (f->dn < 256 * np) f->dn += np;
    for (int k = 0; k < 4; k++) { const int64_t den = f->dn, q = (f->dsum[k] * 16 + (f->dsum[k] >= 0 ? den / 2 : -den / 2)) / den; f->dc[k] = (int16_t)(q > 2047 ? 2047 : q < -2047 ? -2047 : q); }
}

// ---------------------------------------------------------------- phase
static void pf_atab(pf_t *f) {
    f->atab = malloc(65536 * sizeof(int16_t)); if (!f->atab) return;
#ifdef AAF_PH32
    for (int v = 0; v < 65536; v++) f->atab[v] = angle_model32((int8_t)(v & 255), (int8_t)(v >> 8), 0, 0, 0, 0);
#else
    for (int v = 0; v < 65536; v++) f->atab[v] = angle_model((int8_t)(v & 255), (int8_t)(v >> 8), 0.0f, 0.0f, 1.0f, 0.0f);
#endif
}
#if defined(AAF_NEON) && defined(AAF_FP16)
// phases_neon's arithmetic with a zero of 0 and no I / Q balance (those steps leave every value as it is), on samples
// in time order: 16 a pass
static void pf_phases_neon(const int8_t *z, int n, int16_t *P) {
    const float16x8_t c1 = vdupq_n_f16(AT_C1), c3 = vdupq_n_f16(AT_C3), c5 = vdupq_n_f16(AT_C5); const uint16x8_t kc = vdupq_n_u16(0xc000);
    for (int i = 0; i < n; i += 16) {
        const int8x16x2_t v = vld2q_s8(z + 2 * i);
#pragma GCC unroll 2
        for (int h = 0; h < 2; h++) {
            const int16x8_t I = h ? vmovl_high_s8(v.val[0]) : vmovl_s8(vget_low_s8(v.val[0])), Q = h ? vmovl_high_s8(v.val[1]) : vmovl_s8(vget_low_s8(v.val[1]));
            const float16x8_t fx = vcvtq_f16_s16(I), fy = vcvtq_f16_s16(Q);
            const uint16x8_t sw = vcagtq_f16(fy, fx); const float16x8_t den = vbslq_f16(sw, fy, fx), num = vbslq_f16(sw, fx, fy);
            float16x8_t r = vrecpeq_f16(den); uint16x8_t q = vsriq_n_u16(vreinterpretq_u16_f16(den), sw, 1);
            r = vmulq_f16(num, r); q = vandq_u16(q, kc);
            const float16x8_t r2 = vmulq_f16(r, r); float16x8_t pl = vfmaq_f16(c3, r2, c5); pl = vfmaq_f16(c1, pl, r2); pl = vmulq_f16(pl, r);
            int16x8_t t = vcvtnq_s16_f16(pl); t = veorq_s16(t, vreinterpretq_s16_u16(sw)); t = vaddq_s16(t, vreinterpretq_s16_u16(q));
            vst1q_s16(P + i + 8 * h, t);
        }
    }
}
#endif
static void pf_phases(const aaf_t *d, pf_t *f, const int8_t *z, int n, int16_t *P) {
#if defined(AAF_NEON) && defined(AAF_FP16)
    if (!d->ref) { pf_phases_neon(z, n, P); return; }
#endif
    (void)d;
    for (int i = 0; i < n; i++) P[i] = f->atab[(uint8_t)z[2 * i] | (uint16_t)(uint8_t)z[2 * i + 1] << 8];
}

// ---------------------------------------------------------------- steps and slots
static inline int64_t pf_nat(const pf_t *f, int j) { return (f->sp[j] + f->phi) / 125; }   // (places are not negative)
static inline int pf_rate(int A, int k) {                       // a step's level over its native samples (single-step units)
    switch (k) { case 1: return A; case 2: return A >> 1; case 3: return (A * 10923 + 16384) >> 15; case 4: return A >> 2; default: return (A * 6554 + 16384) >> 15; }
}
// The steps j -> j + 1 for j in [j0, j1): first each in the window of its length around the band's middle (T1 less
// 5.6 MHz: +-11.2 / k MHz), then its turn the one nearest k times the median of the four rates around it (the two
// before and the two after; their mean of the middle two, as the click repair's cr_med4). A step that long (k > 5)
// is a hole: the rate before it held.
static void pf_steps(const aaf_t *d, pf_t *f, int nw, int j0) {
    const int T1 = d->T1;
    for (int j = j0; j < nw - 1; j++) {
        const int k = (int)(pf_nat(f, j + 1) - pf_nat(f, j)); f->kq[j] = (uint8_t)(k < 0 ? 0 : k > 255 ? 255 : k);
        if (k < 1 || k > PF_KMAX) { f->r0[j] = j ? f->r0[j - 1] : 0; f->A[j] = (int16_t)(k > 0 ? k * f->r0[j] : 0); continue; }   // (not reached: a gap that long starts the slots afresh)
        const int16_t y = (int16_t)(f->P[j] - f->P[j + 1]);
        const int a0 = k * 4096 + ((int16_t)(uint16_t)(y + k * T1 - k * 16384) >> 2);
        f->A[j] = (int16_t)a0; f->r0[j] = (int16_t)pf_rate(a0, k);
    }
}
static void pf_unwrap(pf_t *f, int nw, int j0, int j1) {
    for (int j = j0; j < j1; j++) {
        const int k = f->kq[j];
        if (k < 1 || k > PF_KMAX) continue;
        const int a = j >= 2 ? j - 2 : 0, b = j >= 1 ? j - 1 : 0, c = j + 1 < nw - 1 ? j + 1 : j, e = j + 2 < nw - 1 ? j + 2 : c;
        const int pred = k * cr_med4(f->r0[a], f->r0[b], f->r0[c], f->r0[e]), a0 = f->A[j];
        f->A[j] = (int16_t)(pred + (((a0 - pred) + 8192) & 16383) - 8192);
    }
}
// boundary weights for a step of k native samples between steps kp and kn, per bin x of the step: the phase at
// x / 125 native samples past the sample, from the 4 samples around (aaf.c gi_weights: exact for a constant
// frequency, least squares over the band with the colour subcarrier weighted; set 0: the straight line), written as
// weights on the three steps (before, this one, after): e = w0 A_before + w1 A + w2 A_after, Q14
static const int16_t *pf_wtab(pf_t *f, int set, int kp, int k, int kn) {
    int16_t **slot_ = &f->wt[set][kp][k][kn];
    if (*slot_) return *slot_;
    int16_t *T = malloc(sizeof(int16_t) * 3 * 125 * (size_t)k); if (!T) return NULL;
    static const double FSC[3] = {0, 3.579545, 4.43361875};
    for (int x = 0; x < 125 * k; x++) {
        const double b = x / 125.0; double w[3];
        if (!set) { w[0] = 0; w[1] = b / k; w[2] = 0; }
        else {
            const double pos[4] = {-kp, 0, k, k + kn}; double c[4];
            gi_weights(pos, 4, b, FSC[set], 0.01, c);
            w[0] = -c[0]; w[1] = c[2] + c[3]; w[2] = c[3];
        }
        for (int i = 0; i < 3; i++) { const long q = lrint(w[i] * 16384.0); T[3 * x + i] = (int16_t)(q > 32767 ? 32767 : q < -32768 ? -32768 : q); }
    }
    *slot_ = T; return T;
}
// the boundaries whose four samples have their steps final (A up to j + 1 <= jmax); each closes a slot
static void pf_slots(aaf_t *d, pf_t *f, int nw, int jmax) {
    int j = f->jb;
    for (;;) {
        const int64_t b = 168 * f->nb;
        while (j + 1 < nw && 125 * pf_nat(f, j + 1) - f->phi <= b) j++;
        if (j + 1 > jmax || j < 1) { if (j < 1 && j + 1 <= jmax) { f->nb++; continue; } break; }
        const int kp = f->kq[j - 1], k = f->kq[j], kn = f->kq[j + 1]; const int x = (int)(b - (125 * pf_nat(f, j) - f->phi));
        int32_t e;
        if (kp >= 1 && kp <= PF_KMAX && k >= 1 && k <= PF_KMAX && kn >= 1 && kn <= PF_KMAX && x >= 0 && x < 125 * k) {
            const int16_t *w = pf_wtab(f, d->iset, kp, k, kn) + 3 * x;
            e = (int32_t)(((int64_t)w[0] * f->A[j - 1] + (int64_t)w[1] * f->A[j] + (int64_t)w[2] * f->A[j + 1] + 8192) >> 14);
        } else e = k > 0 ? (int32_t)((int64_t)x * f->A[j] / (125 * k)) : 0;   // (a hole: the straight line)
        if (f->e_ok) {
            int32_t v = e - f->eb;
            for (int i = f->jb; i < j; i++) v += f->A[i];
            f->sl[f->nsl++] = (int16_t)v;
        }
        f->eb = e; f->jb = j; f->e_ok = 1; f->nb++;
        if (f->nsl >= (int)(sizeof f->sl / sizeof f->sl[0])) break;
    }
}
// 72 slots: a group of 8 "bursts" of 9 slots, as unit_run hands them on (the lanes before it, the line's pixels,
// the colour, the sound, the tracker)
static void pf_group(aaf_t *d, const int16_t *sl) {
    int16_t (*F)[8] = d->hrow[d->hcur], (*Fp)[8] = d->hrow[d->hcur ^ 1];
    for (int m = 0; m < 8; m++) for (int r = 0; r < 9; r++) F[r][m] = sl[9 * m + r];
    int16_t *fo = d->fb + d->fb_n; const int64_t tg = d->fb_n0 + d->fb_n;
    memcpy(fo, sl, 72 * sizeof(int16_t)); d->fb_n += 72;
    const uint32_t aphg = d->aph; const double Sg = d->slip; const uint32_t sphg = d->sph;
    if (d->au_on) au_group(d, (const int16_t (*)[8])F, tg, aphg, 0, 0, 0);
    if (d->fb_n0 + d->fb_n >= d->trk_at) trk_run(d);
    if (d->ln_on) {
        if (d->ln_emit) luma_group(d, (const int16_t (*)[8])F, (const int16_t (*)[8])Fp, (double)tg + Sg, 0, 1);
        if (d->ln_cuse) chroma_group(d, (const int16_t (*)[8])F, (const int16_t (*)[8])Fp, tg, Sg, sphg, 0, 0, 0, 1);
    }
    d->hcur ^= 1;
}

// ---------------------------------------------------------------- the grid's native phase
// Per step the price of each length (|level - k x the local rate|, the rate the median of 7 single-step rates around
// it taken with the shorter length), and for each phi the sum of the longer length's extra price where phi makes the
// step long. cand: the phases to try (n of them; all 125 at a start). Returns the best.
static int pf_phase_fit(const aaf_t *d, pf_t *f, int j0, int n, const int *cand, int nc, int64_t *cost) {
    const int klo = (7 * f->G) / 125, kmj = (7 * f->G + 62) / 125, T1 = d->T1;   // (the shorter length, and the more common one: the rates' reference)
    if (klo < 1 || klo >= PF_KMAX) return cand[0];
    static int32_t D[PF_MAXN];
    int16_t r[PF_MAXN];
    for (int i = 0; i < n - 1; i++) {
        const int16_t y = (int16_t)(f->P[j0 + i] - f->P[j0 + i + 1]);
        r[i] = (int16_t)pf_rate(kmj * 4096 + ((int16_t)(uint16_t)(y + kmj * T1 - kmj * 16384) >> 2), kmj);
    }
    for (int i = 0; i < n - 1; i++) {
        int16_t w[7]; for (int t = 0; t < 7; t++) { int q = i - 3 + t; q = q < 0 ? 0 : q > n - 2 ? n - 2 : q; w[t] = r[q]; }
        const int ref = med7(w); const int16_t y = (int16_t)(f->P[j0 + i] - f->P[j0 + i + 1]);
        int c[2];
        for (int h = 0; h < 2; h++) {
            const int k = klo + h, a = k * 4096 + ((int16_t)(uint16_t)(y + k * T1 - k * 16384) >> 2), e = a - k * ref;
            const int dd = ((e + 8192) & 16383) - 8192; c[h] = dd < 0 ? -dd : dd;
        }
        D[i] = c[1] - c[0];
    }
    int best = cand[0]; int64_t bc = INT64_MAX; const int cst = (7 * f->G) % 125;   // (a unit's pairs are 7 G bins apart: the place in the native sample goes on by cst a step)
    for (int ci = 0; ci < nc; ci++) {
        const int ph = cand[ci]; int64_t s = 0; int q = (int)((f->sp[j0] + ph) % 125);
        for (int i = 0; i < n - 1; i++) { if (q + cst >= 125) { s += D[i]; q += cst - 125; } else q += cst; }
        if (cost) cost[ci] = s;
        if (s < bc) { bc = s; best = ph; }
    }
    return best;
}

// ---------------------------------------------------------------- a unit
static void pf_unit(aaf_t *d, pf_t *f, const uint8_t *s, int64_t pos, int gapped) {
    double tp = d->prof ? now_ns() : 0;
    pf_fuse_unit(d, f, s);
    if (d->prof) { const double tn = now_ns(); d->st.pf_ns_fuse += tn - tp; tp = tn; }
    {   // the envelope figures (C/N, the weak-signal stages, the colour gate) as for a mode 59 unit, on the combined samples
        const int N = f->N; int i = 0;
        while (i < N) {
            const int m = N - i < U - f->nenv ? N - i : U - f->nenv;
            memcpy(f->env + 2 * f->nenv, f->z + 2 * i, (size_t)(2 * m)); f->nenv += m; i += m;
            if (f->nenv == U) { dc_take(d, 0, (const uint8_t *)f->env); f->nenv = 0; }
        }
        d->st.share_b = 0;
    }
    // samples: what was carried, then this unit's; a gap of more than 64 native samples starts the slots afresh
    const int64_t G7 = 7 * (int64_t)f->G;
    if (f->nh > 0 && (gapped || pos - f->sp[f->nh - 1] > 125 * PF_KMAX - 125 || pos - f->sp[f->nh - 1] < G7 / 2)) { f->nh = 0; d->dm_init = 0; d->st.pf_gaps++; }
    const int nh = f->nh, N = f->N, nw = nh + N;
    for (int i = 0; i < N; i++) f->sp[nh + i] = pos + G7 * i;
    pf_phases(d, f, f->z, N, f->P + nh);
    // the grid's phase: at the start, again when a lock comes after a time without one; while locked, the two
    // phases on either side are compared every 16 units and taken when they fit better by far, three times running
    if (!f->phi_ok || (f->stale && d->locked && !d->fast)) {
        int cand[125]; for (int i = 0; i < 125; i++) cand[i] = i;
        f->phi = pf_phase_fit(d, f, nh, N, cand, 125, NULL); f->phi_ok = 1; f->stale = 0; d->st.pf_acq++; f->dr_n = 0; memset(f->dr_c, 0, sizeof f->dr_c);
    } else if (d->locked && !(d->ucount & 15)) {
        const int cand[5] = {f->phi, (f->phi + 124) % 125, (f->phi + 1) % 125, (f->phi + 123) % 125, (f->phi + 2) % 125}; int64_t c[5];
        pf_phase_fit(d, f, nh, N, cand, 5, c);
        for (int i = 0; i < 5; i++) f->dr_c[i] += c[i];
        if (++f->dr_n == 4) {
            int bi = 0; for (int i = 1; i < 5; i++) if (f->dr_c[i] < f->dr_c[bi]) bi = i;
            if (bi && f->dr_c[bi] + 4 * 612 < f->dr_c[0]) f->phi = cand[bi > 2 ? (bi == 3 ? 1 : 2) : bi];   // (a bin at a time)
            f->dr_n = 0; memset(f->dr_c, 0, sizeof f->dr_c);
        }
    }
    if (!d->locked) f->stale = 1;
    d->st.pf_phi = f->phi;
    const int nh2 = f->nh;                                       // (0 when the slots start afresh)
    if (nh2 != nh) { memmove(f->P, f->P + nh, sizeof(int16_t) * (size_t)N); memmove(f->sp, f->sp + nh, sizeof(int64_t) * (size_t)N); }
    const int nw2 = nh2 + N; (void)nw;
    if (!d->dm_init) {                                           // the slots' count starts at the boundary after the second sample
        if (d->T1w != d->T1) { d->T1 = d->T1w; t1_tables(d); }
        const int64_t i1 = 125 * pf_nat(f, 1) - f->phi;
        f->nb = i1 / 168 + 1; f->jb = 0; f->e_ok = 0; f->nsl = 0;
        d->fb_n = 0; d->fb_n0 = f->nb; d->slip = 0; d->sph = 0; d->aph = 0; d->au_have = 0;
        memset(d->sl, 0, sizeof d->sl); memset(d->e8c, 0, sizeof d->e8c); memset(d->hrow, 0, sizeof d->hrow); memset(d->uh, 0, sizeof d->uh); memset(d->vh, 0, sizeof d->vh);
        d->dm_init = 1; d->locked = 0; d->ln_on = 0; d->ln_emit = d->ln_cuse = 0; d->trk_at = 0;
    } else if (d->T1w != d->T1) {
        const int old = d->foffi; retune(d);
        const int16_t dl = (int16_t)(d->foffi - old); for (int i = 0; i < f->nsl; i++) f->sl[i] = (int16_t)(f->sl[i] + dl);
    }
    d->iset = d->imode ? 1 + (d->pal != 0) : 0;
    wk_eval(d);
    // the steps (those carried are taken again: the same values, their neighbours after them are here now), the
    // final turns up to the step whose fourth neighbour is in, the slots up to the boundary that needs it
    const int j0 = nh2 ? 2 : 0;                                  // (the first two carried keep their turns: their neighbours before are gone)
    pf_steps(d, f, nw2, j0);
    const int jfin = nw2 - 4;                                    // steps 0 .. jfin final
    pf_unwrap(f, nw2, j0, jfin + 1);
    pf_slots(d, f, nw2, jfin);
    if (d->prof) { const double tn = now_ns(); d->st.pf_ns_dem += tn - tp; tp = tn; }
    // the groups
    fb_room(d, f->nsl + 2 * 72 + 64);
    int done = 0;
    while (f->nsl - done >= 72) { if (d->fb_n + 72 > FB_N + 20000) fb_room(d, 72 + 64); pf_group(d, f->sl + done); done += 72; }
    if (done) { f->nsl -= done; memmove(f->sl, f->sl + done, sizeof(int16_t) * (size_t)f->nsl); }
    // carried: from two samples before the last boundary's sample on
    int h0 = f->jb - 2; if (h0 < 0) h0 = 0;
    int keep = nw2 - h0; if (keep > PF_HMAX) { h0 = nw2 - PF_HMAX; keep = PF_HMAX; }
    if (f->jb < h0 + 1) { d->dm_init = 0; keep = 0; }            // (should not happen: the slots start afresh)
    memmove(f->P, f->P + h0, sizeof(int16_t) * (size_t)keep); memmove(f->sp, f->sp + h0, sizeof(int64_t) * (size_t)keep);
    memmove(f->A, f->A + h0, sizeof(int16_t) * (size_t)keep); memmove(f->r0, f->r0 + h0, sizeof(int16_t) * (size_t)keep); memmove(f->kq, f->kq + h0, (size_t)keep);
    f->jb -= h0; f->nh = keep;
    if (d->au_qn) au_flush(d);
    d->st.amp_a += 0.05 * (sqrt((double)f->ua / N) - d->st.amp_a); d->st.amp_b += 0.05 * (sqrt((double)f->ub / N) - d->st.amp_b);
    d->ucount++; d->st.units++; d->st.pf_units++; d->st.pf_pairs += (uint64_t)N;
}

static pf_t *pf_get(aaf_t *d) {
    if (d->pf) return d->pf;
    pf_t *f = calloc(1, sizeof *f); if (!f) return NULL;
    pf_atab(f); if (!f->atab) { free(f); return NULL; }
    d->pf = f; pf_reset(d);
    return f;
}
static void pf_geometry(pf_t *f, int G, int N) {
    f->G = G; f->N = N; f->nch = N / PF_CH;
    int bc = (int)lrint(8e-6 * 400e6 / G / PF_CH); if (bc < 2) bc = 2;
    f->bch = bc; f->alpha = exp(-(double)(bc * PF_CH * G) / 400e6 / PF_TAU);
}
// a pair frame: its two units in turn, each placed by its stamp (or after the one before, without one)
static int pf_frame(aaf_t *d, const uint8_t *p, size_t len) {
    uint32_t seq, k; memcpy(&seq, p + 4, 4); memcpy(&k, p + 8, 4);
    const int G = p[26], N = (int)(k / 2);
    if (p[27] < PF_LEVEL || G < 16 || G > 64 || k & 1 || N < PF_CH || N > PF_MAXN || N % PF_CH || len < 78 + (size_t)k * 4) return -1;
    pf_t *f = pf_get(d); if (!f) return -1;
    if (!d->pf_live || (f->started && (G != f->G || N != f->N || seq - f->seq - 1u > 2000u))) { aaf_restart(d); }   // (a new stream, or mode 59 before it)
    d->pf_live = 1;
    if (!f->started || G != f->G || N != f->N) pf_geometry(f, G, N);
    d->st.frames++; d->st.pf_on = 1; d->st.pf_g = G;
    uint32_t lost; memcpy(&lost, p + 28, 4); d->st.lost = lost;
    const int gap = f->started && seq != f->seq + 1u;
    for (int u = 0; u < 2; u++) {
        uint16_t r; uint32_t mc; int16_t ga, gb;
        memcpy(&r, p + (u ? 54 : 44), 2); memcpy(&mc, p + (u ? 50 : 46), 4); memcpy(&ga, p + 70 + 4 * u, 2); memcpy(&gb, p + 72 + 4 * u, 2);
        f->ga = pow(10.0, ga / 320.0); f->gb = pow(10.0, gb / 320.0);
        int64_t pos = f->pos; int gp = u == 0 && gap;
        if (r < N) {                                            // (the radio's count, made 64-bit; a pair's place is 7 bins a cycle)
            if (!f->started) f->m64 = mc; else f->m64 += (uint32_t)(mc - f->m32);
            f->m32 = mc;
            const int64_t at = 7 * (int64_t)f->m64 - 7 * (int64_t)G * r;
            if (f->started && !gp && (at < pos - 7 * G || at > pos + 7 * (int64_t)G * 64)) d->st.tl_slip++;   // (a stamp out of line: taken as it is)
            pos = at;
            d->anc_mc = f->m64; d->anc_m32 = mc; d->anc_bin = 7 * (int64_t)f->m64; d->anc_ok = 1;
        } else if (!f->started) { f->m64 = 0; pos = 7000; }
        else d->st.tl_nostamp++;
        f->started = 1;
        pf_unit(d, f, p + 78 + (size_t)(4 * N * u), pos, gp);
        f->pos = pos + 7 * (int64_t)G * N;
    }
    f->seq = seq;
    return 0;
}
