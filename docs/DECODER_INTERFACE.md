# DMA sample timeline: the interface a decoder builds on

`engine/dma_tl.h`, `engine/dma_tl.c`. This page describes the narrow DMA stream (tap codes 0-3) as the layer delivers
it. A new decoder can rely on everything here. Measurements and method: `sessions/2026-12-04/dmadata/NOTES.md`.

## What goes in

- **The AAD1 frames, in order, as they arrive.** The layer needs these header fields (see `dtl_in_t`):
  - `first`, `k`, the items;
  - `level`, `chain`, `flags`;
  - with format level 2, `st_idx` and `st_e90`.
- **Any radio image:**
  - 1024-item blocks: the owner image 121c035b and s1024;
  - 4094-item blocks: n4094 and s4094;
  - with or without the per-block e90 stamp.
- **The block size is detected from the stream.** No configuration is needed.

## What comes out

One record per native sample that was read:

| field | meaning |
|---|---|
| `x` | the value: I in the low byte, Q in the high byte (int8 each), as the radio gives it |
| `nat` | native index (int64). Consecutive native samples differ by exactly 1. |
| `gap` | native samples **not read** just before this one: 0 inside a block, 1-6 typically at a block reload, larger after lost frames (saturates at 255) |
| `conf` | trust in `nat - nat_prev`: 255 = certain (a value change inside a block), 128 = an extra hold inside a run of equal reads (a real equal pair), 1-254 = a reload decision (margin × 21), 0 = guessed (after lost frames or a restart) |
| `src` | the absolute item index of the read the value came from (for tests) |

- **Time.** Native samples are exactly 250/7 radio cycles apart, 11.2000 MS/s, locked to the radio clock. Time is
  `t = t0 + nat × 250/7` cycles; nothing else is needed.
- **Order and uniqueness.** `nat` is strictly increasing within a chain. Each native sample appears at most once: the
  repeated reads of one hold are merged into one record.
- **Latency.** The layer holds back 48 reads (about 1.2k cycles, about 3 µs), so that each reload is decided with
  the reads after it. `dtl_flush()` empties the buffer.
- **Restarts.** When the chain changes, or a frame carries the restart flag, the layer starts again: the next sample
  has `conf` 0, and `nat` continues at the count it estimates from the read rate. A decoder should treat a `conf` 0
  sample as the start of a new segment.

## Guarantees and their limits (measured on bright, dark, weak and fade recordings)

- **Inside a block the index is exact.**
  - A Viterbi fit over all reads found 0 violations, so the read-to-hold assignment is exactly determined.
  - Remaining errors are about 6e-5 to 1.9e-4 per read: two consecutive holds with an equal value, merged or kept
    by the run-length rule.
  - About 0.03 holds per block are skipped by the 36-cycle read spacing. These show up as `gap` 1 inside a block,
    flagged with `conf` < 255.
- **At a block reload the index step is decided, not observed.** The first read after a reload is always a new
  hold, so the reads themselves never show how many native samples were missed. Against the offline ground truth,
  the decided step is:

  | recording | right | off by 1 | off by more |
  |---|---|---|---|
  | owner VTX, bright (1024 blocks) | 77 % | 19 % | 4 % |
  | radio s4094, dark (ground truth without the burst) | 67 % | 25 % | 7 % |

  `conf` ranks these decisions:

  | `conf` | right (owner, bright) | right (radio s4094, dark) |
  |---|---|---|
  | 0-20 | 30 % | 47 % |
  | 21-63 | 50 % | 58 % |
  | 64-126 | 72 % | 77 % |
  | 127-254 | 86 % | 91 % |
- **There is no drift.** Errors at reloads do not accumulate in time. The layer follows the reads' own clock very
  slowly (1/256 per frame) and, with format level 2, the e90 stamps as a long-term anchor. Each reload error is a
  local ±1-sample shift of everything after it, relative to the samples before it.
- **Reload rates:**
  - 1024-item blocks: one reload per about 700 native samples (about one per line), gap median 105 cycles (about 3
    holds);
  - 4094-item blocks: one per about 2800 native samples (about one per 4 lines), gap median 215 cycles (about 6
    holds), with a tail of bus stalls to 300-500 cycles.

## How a decoder should treat gaps

- **Do not interpolate across a gap as if it were data.** The engine's current adapter (`dma_narrow_tl` in
  `engine/frame_dma.inc`) fills gaps by rotating the last sample at the local frequency, so that the existing
  uniform-grid decoder can run. It marks those samples invalid for frequency (`pl->ngap`, `ARDSP_DMAGAPMASK`).
- **A new decoder should:**
  - fit its sync edges, levels and burst only over real samples, with each sample at its `nat` time;
  - treat a reload as a point where everything after it may be shifted by ±1 sample, with probability
    `1 - conf/255` roughly;
  - align phase-sensitive measurements over several reloads (colour burst, line clock) with a model that allows
    that shift, rather than trusting one.
- **The colour burst is the strongest single check of a reload decision** (one hold = 115° of subcarrier). The
  ground truth used it, but the layer does not: it must work on dark scenes and without a burst.

## Rates and sizes

- Input: 15.2 to 16.2 M reads per second (24 to 26.4 cycles per read). Output: 11.2 M native samples per second,
  less the gaps, which cost 0.4 % of samples with 1024-item blocks and 0.2 % with 4094.
- Per frame: at most `DTL_MAXOUT` = 8192 + 96 records.

## CPU budget

- **Measured on the host** (x86-64, one core, `DTL_DBG=1` prints it): **2.5 ns per read with 4094-item blocks and
  3.3 ns with 1024**.
  - At 16 M reads per second that is 4-5 % of a core.
  - The whole replay (layer plus the existing DMA-N decoder) runs at 23 MS/s on the host, the same with or without
    the layer.
  - The cost is mostly the reload decisions: phase fits against 36 lab-model tables and FM fits, once a block.
    Blocks of 4094 items have 4 times fewer reloads.
- **Estimate for the box's A55** (in-order, about 4-5 times slower than the host per read for this code; not
  measured): 10-16 ns per read, which is **15-25 % of one core**.
  - This leaves about three of the four cores for the decoder, the display and the radio host.
  - Measure it with `DTL_DBG=1` on the box, or with `build/dmaperf-a64`.
