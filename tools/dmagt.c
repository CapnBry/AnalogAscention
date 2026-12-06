// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// dmagt: offline ground truth for the DMA stream's sample timeline, narrow codes (code 0-3: the tap holds each native
// sample 250/7 radio cycles; the DMA reads it about every 24.7 cycles). Part 1 of tools/dmagt.py (which reads its output).
//   dmagt REC.bin OUTPREFIX [max_frames] [block]
// REC: AADR records (aadmarec / aadmarec2 / the engine's DMA record hook). Writes:
//   OUTPREFIX_r.bin  per read: int8 hold increment from the read before in its block (0 = the same hold, 1, 2), uint8 the
//                    read's place inside its hold (units of 1/7 cycle, 0..249)
//   OUTPREFIX_b.bin  per block (blk_t below): its reads, the holds from its first read to its last, the place of both
//   OUTPREFIX_g.bin  per block boundary inside a contiguous stretch (bnd_t): the FM phase across it, the frequency on
//                    each side, and the log likelihood of each hold count n = 0..11 from the last read of the block to
//                    the first of the next; the hardware stamp (format level 2), unwrapped to radio cycles.
// Method. Inside a block a Viterbi search over the reads' place in the hold (250 states of 1/7 cycle, the hold being
// exactly 250/7 cycles): the spacing from read to read is the lab's (24 cycles, 32 / 36 after reads 15, 30, 45, ... of
// the block: dmaradio FINDINGS section 1) plus a small random walk (the stream's drift); an equal pair is the same hold,
// or a new hold of equal value with a small probability (real equal pairs: clipping, the carrier near the LO); a
// different pair is always a new hold. So every hold inside a block is counted, real equal pairs and the rare skipped
// hold (36 > 35.71 cycles) included, and each read's place inside its hold is known.
// Across a boundary the count n is open: each n is scored by the FM phase advance against the frequency on both sides
// (linear fits over the last / first 16 holds); the stamps and a prior on the gap's length are put on by dmagt.py.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

#define Q 250
#define NN 12
typedef struct { int64_t idx0; int32_t pos, nr, C, pF, pL, seg, nreal, ndbl, nviol, partial, nstall, pad; } blk_t;
typedef struct { int32_t k; float dph, fL, fR, sL, sR, ll[NN]; double tau; int32_t wr, pad; } bnd_t;

static uint8_t *buf; static size_t blen;
static int64_t *ridx; static uint16_t *rval; static size_t nrd;
static int8_t *rc; static uint8_t *rp;

static double ang(uint16_t x, double di, double dq) {
    const double I = (int8_t)(x & 0xff) - di, Qv = (int8_t)(x >> 8) - dq;
    return atan2(Qv, I) / (2 * M_PI);
}
static double wrap1(double x) { return x - floor(x + 0.5); }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "dmagt REC.bin OUTPREFIX [max_frames] [block]\n"); return 2; }
    const long maxf = argc > 3 ? atol(argv[3]) : 0; int B = argc > 4 ? atoi(argv[4]) : 0;
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END); blen = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(blen); if (fread(buf, 1, blen, f) != blen) return 1; fclose(f);
    // ---- frames
    size_t cap = blen / 2; ridx = malloc(cap * 8); rval = malloc(cap * 2);
    int nst = 0, stcap = 1 << 20; int64_t *st_i = malloc(stcap * 8); uint32_t *st_e = malloc(stcap * 4);
    uint64_t hi = 0; uint32_t last = 0; int have = 0; long nf = 0; int level = 0;
    for (size_t o = 0; o + 16 <= blen; ) {
        uint32_t mg, ln; memcpy(&mg, buf + o, 4); memcpy(&ln, buf + o + 4, 4);
        const uint8_t *p = buf + o + 16; o += 16 + ln;
        if (mg != 0x52444141u || o > blen || memcmp(p, "AAD1", 4)) continue;
        uint32_t k, first; memcpy(&k, p + 8, 4); memcpy(&first, p + 12, 4);
        level = p[27]; const int hl = level >= 2 ? 54 : 46;
        if (p[26] & 4) continue;
        if (have && first < last && last - first > 0x80000000u) hi += 1ull << 32;
        last = first; have = 1;
        const int64_t s0 = (int64_t)(hi | first);
        for (uint32_t i = 0; i < k && nrd < cap; i++) { uint16_t v; memcpy(&v, p + hl + 2 * i, 2); ridx[nrd] = s0 + i; rval[nrd] = v; nrd++; }
        if (level >= 2) {
            uint32_t si, e; memcpy(&si, p + 46, 4); memcpy(&e, p + 50, 4);
            if (si && (nst == 0 || (int64_t)si != st_i[nst - 1] % (1ll << 32)) && nst < stcap) {
                int64_t sa = (int64_t)(hi | si); if (sa > s0 + (1ll << 31)) sa -= 1ll << 32;
                if (nst == 0 || sa > st_i[nst - 1]) { st_i[nst] = sa; st_e[nst] = e; nst++; }
            }
        }
        if (maxf && ++nf >= maxf) break;
    }
    // ---- DC (for the FM phases)
    double di = 0, dq = 0; long nn = 0;
    for (size_t i = 0; i < nrd; i += 7) if (rval[i]) { di += (int8_t)(rval[i] & 0xff); dq += (int8_t)(rval[i] >> 8); nn++; }
    if (nn) { di /= nn; dq /= nn; }
    // ---- block size: the first read of a block never repeats the read before
    if (!B) {
        static const int cand[] = {1024, 4094, 4095, 4096}; double best = 1;
        for (int c = 0; c < 4; c++) {
            long nb = 0, ne = 0;
            for (size_t i = 1; i < nrd; i++) if (ridx[i] % cand[c] == 0 && ridx[i] == ridx[i - 1] + 1 && rval[i]) { nb++; ne += rval[i] == rval[i - 1]; }
            const double r = nb ? (double)ne / nb : 1; if (nb > 20 && r < best) { best = r; B = cand[c]; }
        }
    }
    fprintf(stderr, "dmagt: %zu reads, level %d, block %d, %d stamps, DC %.2f %.2f\n", nrd, level, B, nst, di, dq);
    // ---- unwrap the stamps (100 MHz, reset every 1,703,937 ticks) to radio cycles
    double *st_t = malloc((nst + 1) * sizeof(double)); int32_t *st_w = malloc((nst + 1) * 4);
    { double base = 0; int w = 0; for (int i = 0; i < nst; i++) { if (i && st_e[i] < st_e[i - 1]) { base += 1703937.0; w++; } st_t[i] = 4.0 * (base + st_e[i]); st_w[i] = w; } }
    // ---- blocks
    rc = calloc(nrd, 1); rp = calloc(nrd, 1);
    size_t nbk = 0, bcap = nrd / 500 + 64; blk_t *bk = calloc(bcap, sizeof *bk);
    int seg = 0;
    for (size_t i = 0; i < nrd; ) {
        size_t j = i + 1;
        while (j < nrd && ridx[j] == ridx[j - 1] + 1 && ridx[j] % B) j++;
        if (nbk == bcap) { bcap *= 2; bk = realloc(bk, bcap * sizeof *bk); }
        if (i && ridx[i] != ridx[i - 1] + 1) seg++;
        bk[nbk].idx0 = ridx[i]; bk[nbk].pos = (int32_t)i; bk[nbk].nr = (int32_t)(j - i); bk[nbk].seg = seg; bk[nbk].partial = ridx[i] % B != 0;
        nbk++; i = j;
    }
    // ---- Viterbi inside each block
    float V[Q], W[Q]; uint8_t *bp = malloc((size_t)8192 * Q), *sbit = malloc((size_t)8192 * Q);
    const double LE = getenv("GT_LE") ? atof(getenv("GT_LE")) : log(2e-3), LV = -40, LH = getenv("GT_LH") ? atof(getenv("GT_LH")) : -7, LS = getenv("GT_LS") ? atof(getenv("GT_LS")) : -7, LST = getenv("GT_LST") ? atof(getenv("GT_LST")) : -14;       // a new hold of equal value; a different value on the same hold
    float jw[7]; for (int w = -3; w <= 3; w++) jw[w + 3] = (float)(-0.5 * w * w / (1.5 * 1.5));
    for (size_t b = 0; b < nbk; b++) {
        const int p0 = bk[b].pos, nr = bk[b].nr, n0 = (int)(bk[b].idx0 % B);
        if (nr > 8192) { fprintf(stderr, "block too long\n"); return 1; }
        for (int q = 0; q < Q; q++) V[q] = 0;
        for (int r = 1; r < nr; r++) {
            const int n = n0 + r, hic = n >= 16 && (n - 16) % 15 == 0;
            const uint16_t x = rval[p0 + r], y = rval[p0 + r - 1]; const int zero = !x || !y, eq = x == y;
            float obs[3];
            if (zero) obs[0] = obs[1] = obs[2] = 0;
            else if (eq) { obs[0] = 0; obs[1] = (float)LE; obs[2] = (float)(2 * LE); }
            else { obs[0] = (float)LV; obs[1] = 0; obs[2] = 0; }
            // spacings (1/7 cycle): 24 cycles; 32 / 36 after the lab's hiccup reads; anywhere, rarely, a hiccup or a stolen
            // slot (+24 cycles: a radio-CPU access to the BB bus)
            int sp[8], ns = 0; float lp[8];
            if (hic) { sp[ns] = 224; lp[ns++] = -0.8f; sp[ns] = 252; lp[ns++] = -0.8f; sp[ns] = 168; lp[ns++] = (float)LH; sp[ns] = 392; lp[ns++] = (float)LS; }
            else { sp[ns] = 168; lp[ns++] = 0; sp[ns] = 224; lp[ns++] = (float)LH; sp[ns] = 252; lp[ns++] = (float)LH; sp[ns] = 336; lp[ns++] = (float)LS; }
            for (int q = 0; q < Q; q++) W[q] = -1e30f;
            uint8_t *bq = bp + (size_t)r * Q;
            for (int a = 0; a < ns; a++) for (int w = -3; w <= 3; w++) {
                const int s = sp[a] + w; const float base = lp[a] + jw[w + 3];
                // q + s < Q: c 0; < 2Q: c 1; else c 2 (s <= 400)
                int q = 0; const int e0 = Q - s < 0 ? 0 : Q - s, e1 = 2 * Q - s > Q ? Q : 2 * Q - s;
                for (const float b0 = base + obs[0]; q < e0; q++) { const float v = V[q] + b0; if (v > W[q + s]) { W[q + s] = v; bq[q + s] = (uint8_t)q; } }
                for (const float b1 = base + obs[1]; q < e1; q++) { const float v = V[q] + b1; const int t = q + s - Q; if (v > W[t]) { W[t] = v; bq[t] = (uint8_t)q; } }
                for (const float b2 = base + obs[2]; q < Q; q++) { const float v = V[q] + b2; const int t = q + s - 2 * Q; if (v > W[t]) { W[t] = v; bq[t] = (uint8_t)q; } }
            }
            {   // a stall (the DMA's FIFO full, the bus taken): one or more holds pass, the phase starts afresh
                int qb = 0; for (int q = 1; q < Q; q++) if (V[q] > V[qb]) qb = q;
                const float v = V[qb] + (float)LST + obs[1];
                for (int q = 0; q < Q; q++) if (v > W[q]) { W[q] = v; bq[q] = (uint8_t)qb; sbit[(size_t)r * Q + q] = 1; } else sbit[(size_t)r * Q + q] = 0;
            }
            float mx = -1e30f; for (int q = 0; q < Q; q++) if (W[q] > mx) mx = W[q];
            for (int q = 0; q < Q; q++) V[q] = W[q] - mx;
        }
        int q = 0; for (int qq = 1; qq < Q; qq++) if (V[qq] > V[q]) q = qq;
        int C = 0, nreal = 0, ndbl = 0, nviol = 0, nstall = 0;
        bk[b].pL = q;
        for (int r = nr - 1; r >= 1; r--) {
            const int qp = bp[(size_t)r * Q + q];
            const int n = n0 + r, hic = n >= 16 && (n - 16) % 15 == 0; (void)hic;
            // the spacing used: the only s in [164, 256] with qp + s = q + c Q
            int c = 0; while (qp + 164 > q + c * Q) c++;   // (spacings 164 .. 395: c is the smallest that fits)
            const int stall = sbit[(size_t)r * Q + q];
            if (stall) { c = q > qp ? 1 : 1; nstall++; c = -1; }   // (a stall: the count is open, -1; decided like a boundary)
            rc[p0 + r] = (int8_t)c; rp[p0 + r] = (uint8_t)q; C += c < 0 ? 1 : c;
            const uint16_t x = rval[p0 + r], y = rval[p0 + r - 1];
            if (x && y && c >= 0) { if (x == y && c >= 1) nreal++; if (x != y && c == 0) nviol++; }
            if (c == 2) ndbl++;
            q = qp;
        }
        rc[p0] = 0; rp[p0] = (uint8_t)q; bk[b].pF = q; bk[b].C = C; bk[b].nreal = nreal; bk[b].ndbl = ndbl; bk[b].nviol = nviol; bk[b].nstall = nstall;
    }
    // ---- boundaries: FM scores for n = 0 .. NN-1 holds from the last read of block k to the first of block k + 1.
    // Each side: the distinct holds' phases (up to M), unwrapped, a straight line (constant frequency) over the last /
    // first m of them, m = 4, 8, 16 or 32 whichever predicts the boundary best (residual floor: the stream's own phase
    // noise); the advance over n holds is n times the two sides' mean frequency.
    size_t ng = 0; bnd_t *bd = calloc(nbk + 1, sizeof *bd);
    enum { M = 32 };
    typedef struct { double th[4], f[4], rho[4]; int ok[4]; } side_t;
    side_t *sdv = calloc(2 * (nbk + 1), sizeof *sdv);
    int si = 0;
    for (size_t b = 0; b + 1 < nbk; b++) {
        if (bk[b + 1].seg != bk[b].seg || bk[b + 1].partial) continue;
        bnd_t *g = &bd[ng]; memset(g, 0, sizeof *g); g->k = (int32_t)b; g->tau = -1;
        double hl[M], tl[M], hr[M], tr[M]; int nl = 0, nr_ = 0;
        { int h = 0; for (int r = bk[b].pos + bk[b].nr - 1; r >= bk[b].pos && nl < M; r--) {
              if (nl == 0 || rc[r + 1] > 0) { hl[nl] = -h; tl[nl] = ang(rval[r], di, dq); nl++; }
              if (rc[r] < 0) break;
              h += rc[r]; } }
        { int h = 0; for (int r = bk[b + 1].pos; r < bk[b + 1].pos + bk[b + 1].nr && nr_ < M; r++) {
              if (r > bk[b + 1].pos) { if (rc[r] < 0) break; h += rc[r]; }
              if (nr_ == 0 || rc[r] > 0) { hr[nr_] = h; tr[nr_] = ang(rval[r], di, dq); nr_++; } } }
        for (int sd = 0; sd < 2; sd++) {
            const double *hh = sd ? hr : hl, *tt = sd ? tr : tl; const int m = sd ? nr_ : nl; side_t *S = &sdv[2 * ng + sd];
            double u[M]; u[0] = tt[0];
            for (int j = 1; j < m; j++) u[j] = u[j - 1] + wrap1(tt[j] - tt[j - 1]);      // (unwrapped, along the holds away from the boundary)
            for (int w = 0; w < 4; w++) {
                const int mm = 4 << w; S->ok[w] = mm <= m;
                if (!S->ok[w]) continue;
                double sx = 0, sy = 0, sxx = 0, sxy = 0;
                for (int j = 0; j < mm; j++) { sx += hh[j]; sy += u[j]; sxx += hh[j] * hh[j]; sxy += hh[j] * u[j]; }
                const double den = mm * sxx - sx * sx, a1 = (mm * sxy - sx * sy) / den, a0 = (sy - a1 * sx) / mm;
                double rs = 0; for (int j = 0; j < mm; j++) { const double e_ = u[j] - a0 - a1 * hh[j]; rs += e_ * e_; }
                S->th[w] = a0; S->f[w] = a1; S->rho[w] = sqrt(rs / (mm - 2));
            }
        }
        g->dph = (float)wrap1(tr[0] - tl[0]);
        while (si < nst && st_i[si] < bk[b + 1].idx0) si++;
        if (si < nst && st_i[si] == bk[b + 1].idx0) { g->tau = st_t[si]; g->wr = st_w[si]; }
        ng++;
    }
    // the noise floor: the 20th percentile of the 16-hold fits' residual
    double floor_ = 0.01;
    { double *v = malloc(2 * ng * sizeof *v); int c = 0;
      for (size_t i = 0; i < 2 * ng; i++) if (sdv[i].ok[2]) v[c++] = sdv[i].rho[2];
      if (c > 20) { for (int i = 0; i < c; i++) for (int j = i + 1; j < c && j < i + 400; j++) if (v[j] < v[i]) { const double t = v[i]; v[i] = v[j]; v[j] = t; }   // (partial: good enough)
          double lo = v[0]; int nlo = 0; for (int i = 0; i < c; i++) if (v[i] <= lo) nlo++;
          // percentile by counting
          double best = 0; for (int it = 0; it < 60; it++) { double t = 0.001 * pow(1.12, it); int cnt = 0; for (int i = 0; i < c; i++) cnt += v[i] <= t; if (cnt <= c / 5) best = t; }
          floor_ = best > 0.002 ? best : 0.002; (void)nlo; }
      free(v); }
    fprintf(stderr, "dmagt: FM phase noise floor %.4f turns\n", floor_);
    for (size_t i = 0; i < ng; i++) {
        bnd_t *g = &bd[i]; double th[2], fq[2], vth[2], vf[2]; int ok = 1;
        for (int sd = 0; sd < 2; sd++) {
            const side_t *S = &sdv[2 * i + sd]; double best = 1e30; int bw = -1;
            for (int w = 0; w < 4; w++) if (S->ok[w]) {
                const double mm = 4 << w, r = S->rho[w] > floor_ ? S->rho[w] : floor_;
                const double vt = r * r * 4.0 / mm, vv = r * r * 12.0 / (mm * mm * mm), sc = vt + 4 * vv;
                if (sc < best) { best = sc; bw = w; th[sd] = S->th[w]; fq[sd] = S->f[w]; vth[sd] = vt; vf[sd] = vv; }
            }
            if (bw < 0) ok = 0;
        }
        if (!ok) { for (int n = 0; n < NN; n++) g->ll[n] = 0; g->sL = g->sR = -1; continue; }
        // left: h <= 0, its fit at 0 is the last hold; right: h >= 0 (its frequency is per hold forwards; left's too since
        // h decreases away from the boundary and the line is in h)
        const double fL = fq[0], fR = fq[1], d = wrap1(th[1] - th[0]);
        g->fL = (float)fL; g->fR = (float)fR; g->sL = (float)sqrt(vth[0]); g->sR = (float)sqrt(vth[1]);
        for (int n = 0; n < NN; n++) {
            const double pred = n * 0.5 * (fL + fR), r = wrap1(d - pred);
            const double s2 = vth[0] + vth[1] + 0.25 * n * n * (vf[0] + vf[1]) + pow(0.25 * n * (fR - fL), 2) + 2 * floor_ * floor_;
            double l = 0; for (int m = -1; m <= 1; m++) l += exp(-0.5 * (r + m) * (r + m) / s2);
            g->ll[n] = (float)(log(l + 1e-300) - 0.5 * log(s2));
        }
    }
    char pth[1024];
    snprintf(pth, sizeof pth, "%s_r.bin", argv[2]); f = fopen(pth, "wb");
    for (size_t i = 0; i < nrd; i++) { fputc((uint8_t)rc[i], f); fputc(rp[i], f); } fclose(f);
    snprintf(pth, sizeof pth, "%s_b.bin", argv[2]); f = fopen(pth, "wb"); fwrite(bk, sizeof *bk, nbk, f); fclose(f);
    snprintf(pth, sizeof pth, "%s_g.bin", argv[2]); f = fopen(pth, "wb"); fwrite(bd, sizeof *bd, ng, f); fclose(f);
    long tr_ = 0, td = 0, tv = 0, th = 0, ts = 0; for (size_t b = 0; b < nbk; b++) { tr_ += bk[b].nreal; td += bk[b].ndbl; tv += bk[b].nviol; th += bk[b].C; ts += bk[b].nstall; }
    fprintf(stderr, "dmagt: %zu blocks, %zu boundaries; holds inside blocks %ld: real equal pairs %ld, skipped holds %ld, violations %ld\n", nbk, ng, th, tr_, td, tv);
    return 0;
}
