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
