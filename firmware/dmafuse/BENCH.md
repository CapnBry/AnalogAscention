# dmafuse on the bench (VRX Pro, 2026-12-16, RAM-loaded image fad0062e..., no RF signal: noise only)

Session g1 (`fuse.sh` stages; the unit back in HD after the session):
- F1: HCLK 400 refused (-22); clock words stock.
- F2: STREAM mode 61 HW at stock clock: 7.576 M pairs/s, 10 s, 0 errors.
- F3: hclk 300 + 0x20c 0x30000000 + w20a taps: 9.836 M pairs/s, 39.7 MB/s, 120 s, 0 errors; the clock read stock
  right after the stream stopped (lowered by the image).
- F4: policies, 10 s each, 0 errors: A held = 1225/1225 units A; B held = 1225/1225 B; dual = 1225/1225 dual;
  auto = 930 dual / 293 A+tail / 2 B+tail (402 changes; noise levels A 38, B 13). No single unit read a native sample
  twice. 9.70-9.92 M pairs/s.
- F5: dead man 2 s without renewal: error frame code 85 at ~2 s, clock back at stock.
Not yet run: F6 (engine end to end with AA_FUSION_STREAM=1) and anything with a picture.
- F6: this branch's receiver (static aarch64 build), RAM-staged, `AA_FUSION_STREAM=1 AA_FIELD_WD=0`, image dmafuse:
  the engine started mode 61 with hclk 300 + 20 MS/s + w20a, 9.81-9.83 M pairs/s, 39.2-39.3 MB/s, 4865-4875
  frames/s, 0 seq/unit gaps, restarts, broken, bad or error frames over 25 s; whole receiver 9.8 % CPU of 400
  (reader thread 7.0 %; no decoder hooked, so no picture). `analogascention-ctl stop` returned the unit to HD.

# Image 271f0342... (chained units, the order stamps, HCLK op 10): to run (2026-12-16, offline-built, not yet on the box)

Stages `g1`-`g7` of `bandwidth/fusionradio/bench/run/fuse2.sh` (same layout as `fuse.sh`; the request files of
`bench/req` now also hold `opt_*.req`); `bench/order.py` and `bench/kinds.py` on the `r_g*.bin` records.
- g1: op 10 a 32 refused (-22), the defaults taken (0); clock words unchanged.
- g2 (taps, chained, hclk 300 + 20 MS/s + w20a, 120 s): 0 error frames; header 64 bit 0 set in every unit but the
  first (order.py "chained in" ~100 %); more pairs/s than fad0062e's 9.836 (its units every ~81985 cycles: 80640 of
  reads + ~1345 of CPU arm; chained: one end-stamp read and two LLI fetches a channel, ~200 cycles: about 9.97 M
  pairs/s, inferred); the clock at stock after the stop.
- g3 (counter source, chained, 20 s): order.py: o per unit and "o not constant over the unit" (lab n6: 1.5 %); the
  time between units per channel (expected ~150-250 cycles); "o change from a unit to the chained one after it":
  mostly 0 is good; a spread (a random walk of o) means chains should be cut (op 10 a [15:8]); the start / end
  stamp differences per o (whether they tell o apart).
- g4 (counter source, not chained): o after a fresh start each unit (lab n6: 0 71 %, 1 29 %).
- g5 (counter source with n1 2 / 3, n0 2, priority 0 / 1): looking for an option where every unit has the same o.
- g6 (policy 1, chained, taps): kinds.py "single units whose two halves are all equal: 0"; units after a probe-tail
  unit as aligned as others (the tail now on both channels).
- g7 (dead man while chained): error frame 85 at ~2 s; the clock back at stock.
