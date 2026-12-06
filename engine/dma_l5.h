// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Format level 5 (STREAM mode 53, radio image dd3; sessions/2026-12-04/dualdma NOTES 9): the radio's exact unit stamps
// and the line that maps them onto the timeline's time axis.
//
// A level-5 frame carries R (u32 at 12: the stream read index of its first read) and up to two unit stamps (r0 at 44 /
// t0 at 46, t1 at 50 / r1 at 54): r = the stamped read's index within its unit (0xffff: none), t = the radio CPU's
// mcycle at that read, less a constant. The stamped read is the first read after the CPU's slot (a FIFO hiccup of 48
// cycles, 52 - 60 in ~0.2 %), which the radio takes at the unit's first hiccup (A: r = 32) or second (B: r = 31, 27 - 30
// after a short group, 16 at the first). The lab proof (counter source, 14 runs): the stamped read is the true one in
// 100 %, its time against the read clock sd 1.2 cycles, |res| <= 2. mcycle (400 MHz) and the read clock drift apart by
// ~0.3 ppm: a line, not a fixed ratio.
//
// The timeline (dma_tl4.c) keeps time in 1/7 radio cycle (a native sample is 125). dl5_line_t follows
// P = (native index x 125 + phase) of the stamped reads against their mcycle: P = p0 + 7 (t - t0) (1 + d), a slow
// type-2 loop over the stamps (the residual of the path dtl4 chose at each stamp). The line is what makes the count
// exact: a stamped read's place on the axis is known to ~2 cycles, i.e. its native index exactly.
#ifndef DMA_L5_H
#define DMA_L5_H
#include <stdint.h>
#include <math.h>

#define DL5_NMAX 2                     // stamps a frame (one per unit)

typedef struct {
    int have, n, off;                  // anchored; stamps taken; consecutive stamps the chosen path needed an odd slot
    double p0, d;                      // P at mcycle t0 (1/7 cycle), rate excess (1 + d)
    int64_t t0;                        // (unwrapped mcycle)
    uint32_t mc_last; int64_t mc64; int mc_have;   // mcycle unwrap
    int rig, out;                      // (level 8: dense stamps: a stiff line, residuals over 5 cycles left out; outliers in a row)
} dl5_line_t;

static inline void dl5_reset(dl5_line_t *l) { l->have = 0; l->n = 0; l->off = 0; l->d = 0; l->mc_have = 0; l->out = 0; }
// mcycle on 64 bits (wraps every 10.7 s; a step of over 2^30 cycles (2.7 s) between stamps: the line is dropped)
static inline int64_t dl5_unwrap(dl5_line_t *l, uint32_t mc) {
    if (!l->mc_have) { l->mc64 = mc; l->mc_have = 1; }
    else {
        const int32_t dm = (int32_t)(mc - l->mc_last);
        if (dm > (1 << 30) || dm < -(1 << 30)) l->have = 0;
        l->mc64 += dm;
    }
    l->mc_last = mc; return l->mc64;
}
static inline double dl5_pred(const dl5_line_t *l, int64_t t) { return l->p0 + 7.0 * (double)(t - l->t0) * (1.0 + l->d); }
// the path's P at a stamp (t): the line follows it (anchors at the first)
static inline void dl5_update(dl5_line_t *l, int64_t t, double P) {
    if (!l->have) { l->have = 1; l->p0 = P; l->t0 = t; l->d = 0; l->n = 1; l->off = 0; return; }
    const double dt = (double)(t - l->t0);
    if (dt <= 0) return;
    const double pr = dl5_pred(l, t), e = P - pr;
    double g1 = l->n < 8 ? 0.5 : l->n < 64 ? 0.25 : 0.125;
    if (l->rig) {
        // (level 8: ~20 stamps a unit, the clocks drift ~0.3 ppm (0.002 cycle a stamp): a stiff line, which the path
        // must follow rather than lead; a residual over 5 cycles is the path's error (a native is 17.9), not the line's;
        // 24 in a row: the line is wrong, start again)
        if (l->n >= 16 && fabs(e) > 7.0 * 5) { if (++l->out >= 24) l->have = 0; return; }
        l->out = 0; g1 = l->n < 8 ? 0.5 : l->n < 32 ? 0.25 : l->n < 128 ? 1.0 / 16 : 1.0 / 64;
    }
    const double g2 = g1 * g1 / 4;
    l->p0 = pr + g1 * e; l->t0 = t;
    const double nd = l->d + g2 * e / (7.0 * dt);
    if (fabs(nd) < 50e-6) l->d = nd;                   // (the clocks' drift is ~0.3 ppm: anything near 50 is a bad stamp run)
    if (l->n < 1000000000) l->n++;                   // (capped: level 8 passed INT_MAX after ~3 h)
}
// cycles from a unit's first read to its stamped read r: (r - 1 - h) x 24 + h x 34 + 48 (h of the unit's usual long
// spacings come before the CPU's slot: A after reads 31, 61, ..; B after 15, 30, ..)
static inline int dl5_cyc_to(int r, int isB) {
    int h = 0;
    if (isB) { for (int g = 16; g < r; g += 15) h++; } else { for (int g = 32; g < r; g += 30) h++; }
    return (r - 1 - h) * 24 + h * 34 + 48;
}
#endif
