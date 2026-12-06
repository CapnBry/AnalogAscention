// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// DMA sample timeline (narrow codes 0-3): the radio's DMA reads into native samples with their true index.
// Contract: docs/DECODER_INTERFACE.md. Measurements: sessions/2026-12-04/dmadata/NOTES.md.
//
// In: the AAD1 frames as they come (any image: 1024- or 4094-item blocks, with or without the format level 2 stamp).
// Out: one sample per native sample read (11.2 MS/s, 250/7 radio cycles each), in order, each with
//   - nat:  its native index (int64, +1 per native sample; time = nat * 250/7 cycles + a constant),
//   - gap:  native samples not read just before it (0 inside a run; the DMA's block reloads leave 1-6),
//   - conf: how sure its index is against the sample before: 255 certain (a value change inside a block), lower at a
//           block reload (the decision's margin) and after lost frames (0).
// The layer works 48 reads behind the stream (each reload is decided with the reads after it); dtl_flush() empties it.
#ifndef DMA_TL_H
#define DMA_TL_H
#include <stdint.h>

#define DTL_TH (250.0 / 7.0)           // radio cycles per native sample, codes 0-3 (11.2 MS/s)
#define DTL_LAG 48                     // reads held back
#define DTL_MAXOUT (8192 + 2 * DTL_LAG)
// Format level 7 (STREAM mode 53 with counter segments, radio image dd6; sessions/2026-12-04/dualdma NOTES 11): every
// DMA block of samples (a "segment": a unit, or a part of one) starts right after a DMA read of the radio's 100 MHz
// counter BB+0xe90 (1 tick = 4 radio cycles, wraps at DTL_E90P). The parser takes the counters out of the samples;
// per segment: its first read (index in the frame's samples), the counter read before it, flags.
#define DTL_NSG 40
#define DTL_NST 48                     // (format levels 5 / 8: stamps a frame at most: two unit stamps + level 8's dense ones)
#define DTL_E90P 1703937u              // the counter's period (ticks)
typedef struct {
    int n;                             // segments in the frame (0: not level 7)
    int32_t j[DTL_NSG];                // first read of segment g (index in the frame's samples)
    uint32_t c[DTL_NSG];               // the counter read just before it (ticks)
    uint8_t f[DTL_NSG];                // bit 0: chain B (32-bit reads), bit 1: a unit's first segment
} dtl_seg_t;

typedef struct {                       // one AAD1 frame's fields the layer uses (ardsp_dma_parse gives them)
    uint32_t first, k;                 // index of the first item, items
    const uint16_t *s;                 // the items (I low byte, Q high byte)
    int level, chain, flags;           // header byte 27 (2: stamp present), chain, flags (4: error frame, 8: restart)
    uint32_t st_idx, st_e90;           // format level 2: first item after the stamped boundary, BB+0xe90 there
    int mode, guard;                   // wide layer (dma_tl4): header byte 24 (STREAM mode) and, level 3, the u16 at byte 66
    uint32_t mcycle, items;            // wide layer: the frame's stamp (mcycle when the radio wrote items; 0: none)
    int nu, u0n, probes; uint8_t ub[2]; // wide layer, format level 4 (mode 53): units (0: one, chain A), unit 0's reads, chain B each; auto (probes)
    uint8_t nx_ok, nx_b; int32_t nx_j; uint32_t nx_mc;  // wide layer, format level 5 with byte 25 bit 7 (image dd8): the next frame's unit-0 stamp (read k + r)
    int nst; int32_t st_j[DTL_NST]; uint32_t st_mc[DTL_NST];   // wide layer, format level 5: exact unit stamps (read st_j of the frame at mcycle st_mc; level 8: and the dense ones, in read order)
    const dtl_seg_t *sg;               // wide layer, format level 7: the counter segments (NULL or n 0: none)
} dtl_in_t;

typedef struct {
    int n;                             // samples out
    uint16_t x[DTL_MAXOUT];            // values
    int64_t nat[DTL_MAXOUT];           // native index
    uint8_t gap[DTL_MAXOUT];           // native samples missing before (saturates at 255)
    uint8_t conf[DTL_MAXOUT];          // 255 sure .. 0 guessed
    int64_t src[DTL_MAXOUT];           // the read (absolute item index) it came from (for tests and analysis)
} dtl_out_t;

typedef struct {                       // running statistics
    int B;                             // block size found (0: not yet)
    uint64_t reads, samples, blocks, real_eq, restarts;
    uint64_t dec[4];                   // reload decisions by margin: < 1, 1-3, 3-6, >= 6 (log likelihood)
    uint64_t nhist[12];                // native samples advanced across a reload (n; gap = n - 1)
    double gap_mean, gap_sd;           // the learnt reload gap (cycles, last read to first read)
    uint64_t stamps; double st_sd;     // stamps used; spread of the stamp against the count (cycles)
} dtl_stats_t;

typedef struct dtl dtl_t;
dtl_t *dtl_new(void);
void dtl_free(dtl_t *t);
void dtl_reset(dtl_t *t);                                   // forget everything (a retune, another chain)
int dtl_push(dtl_t *t, const dtl_in_t *in, dtl_out_t *o);   // one frame in; o->n samples out (returns o->n)
int dtl_flush(dtl_t *t, dtl_out_t *o);                      // the reads held back, out
void dtl_get_stats(const dtl_t *t, dtl_stats_t *s);
#endif
