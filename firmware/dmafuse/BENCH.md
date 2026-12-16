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

# Image 271f0342... (chained units, the order stamps, HCLK op 10): bench 2026-12-16

Session g2run (`bandwidth/fusionradio/bench/run/fuse2.sh` stages g1-g7, records in `bench/run/rec/g2run`; the unit back
in HD after it). Analysis: `bench/order.py`, `bench/order2.py` (stamps against the counter source), `replay/replay.c`
(the engine's parser on the records). [measured] unless marked.
- g1: op 10 with a bad option refused (-22), the defaults taken; clock words unchanged.
- g2 (taps, chained, hclk 300 + 20 MS/s + w20a, 120 s): 9.968 M pairs/s (fad0062e: 9.836), 40.26 MB/s, 0 error,
  seq or unit gaps; every unit but the first chained in; the clock at stock after the stop.
- Between units, chained, per channel: 150-200 cycles (mostly 152-160 and 192-200), against ~1345 for a CPU arm.
- g4 (counter source, not chained, every unit armed by the CPU): o = 0 / 1 / 2 in 633 / 474 / 3 of 1110 units; one
  o over the whole unit in 1106. Start stamps B - A = 5 ticks whatever o (useless for o: channel 1's stamp -> data
  delay is 21 ticks for o = 0 and 28 for o = 1, and only the data show it). End stamps B - A: 6 (o = 0) vs 12
  (o = 1), with outliers.
- g3 / g5 (counter source, chained): o does NOT stay bounded. With n0 = n1 (defaults, priority 0 or 1) it does a
  random walk from unit to unit (82 % of steps 0, the rest +-1 .. 5): after 1225 units |o| reached 42-74, by the
  default over 20 s up to 503. With n0 != n1 it drifts by n1 - n0 a unit (n1 2: +1, n1 3: +2, n0 2: -1) up to
  ~880. The g5 runs "o = -1 in every unit" (n0 2, priority 1) were an artefact of the first order.py (its o stopped
  at -1): channel 1 runs AHEAD by a growing amount, not a fixed order. No setting keeps o constant while chained.
- o is constant inside a chained unit while |o| <= 8 (all such units but one: >= 99 % of their pairs at one o); with
  larger |o| it shifts inside the unit (the other channel's unit border falls inside it), e.g. default g3: one o
  in only 191 of 1110 units.
- g6 (policy 1, chained, taps): 798 dual / 423 A+tail / 4 B+tail, no single unit read a native sample twice,
  9.97 M pairs/s.
- g7 (dead man while chained): error frame 85, the clock back at stock.

## The order estimate (engine/aa_fusion.c: order, order_conf)

order = floor(dE / 10), dE = end stamp B - end stamp A (header 60 - 16, e90 ticks). Against the counter-source truth
(the unit's majority o), through the engine's own parser:
- CPU-armed units (g4): right in 1081 of 1110 (97.4 %); flagged sure (order_conf 2: dE mod 10 in 1 .. 8) 1095, right
  1073 (98.0 %); the other 15 (dE mod 10 = 9 / 0) right 8.
- Chained units with |o| <= 8 (order_conf 1): right 89.6 % (g3), 92.8 % (priority 0), 88.5 % (priority 1).
- Chained units with |o| > 8: order_conf 0 (the order moves inside the unit).
- The start stamps tell nothing at a CPU arm; for chained units they are the unit before's end stamps (o moves at
  the border: start rule 84-92 %).
- Fitted alternatives (round((dE - 6) / 9.5): 97.7 % on g4) are no better and fail for large o.

For a decoder that needs the pairing, the measured choice is no chaining (op 10 a 1, AA_FUSION_OPT=1): o in
{0, 1} (99.7 %), constant in 99.6 % of units, known from the end stamps in 98 % of them, for a ~1.6 % time gap.
A chain length of 3-4 (op 10 a [15:8]) would keep |o| <= 8 in > 99.9 % of units [inferred from the measured steps]
with ~0.6 % gap, but its chained units are only ~90 % right. Not yet run: chain lengths, policies with the counter
source, the end-stamp rule for probe-tail units (order_conf 0 for them).

## The rate word 0x20c = 0x30000000 is not used (bench 2026-12-16, VTX on)

[measured, coordinator's session]
- **Not a native-rate change.** With a real signal, the pair data at 0x30000000 show a ~22.7 MS/s timebase with
  irregular ~2-sample skips (inner step 0.88), although the header's rate word reads 0x30000000.
- **Not an engine or latch effect.** The same happens in the lab's own order: the ordinary periodic sweep step, the
  rate POKE with its held restart, aaprec -W. The word thins the 22.4 MS/s-grid stream instead of resampling it.
- **Not visible in the earlier tests.** F3, F6 and g2 ran with the noise floor or the counter source. The earlier
  "every native sample read once" (lab mr2) rests on the x7 duplicate test, which cannot tell resampling from thinning.
- **The default rate word (0x276db6dc) gives a clean, deterministic beat** against the reads: one skip every
  8.18 reads.
- **Decision:** the pair stream moves to the radio's own rate word and taps. No radio change is needed: the image
  never writes 0x20c or the taps.
- **Open:** the engine (`engine/aa_fusion.c`) still writes 0x30000000 and w20a by default. AA_FUSION_RATE=0
  AA_FUSION_TAPS=0 turns both off.

## Image 8bc01654... (quiet units): to run (2026-12-16)

Why [measured, the coordinator's VTX-on record `fusiondec/pic/p6/rec_fusedual_r0.bin`, image 271f0342 not chained,
3000 units]: 85132 cycles unit to unit (9.47 M pairs/s), 4228 of them between a unit's end stamp and the next start
stamp; the reads on the 20-cycle grid for the first ~875-1000 pairs of every unit, then late with jumps (slips.py:
11 / 29 / 46 cycles behind at the end); start stamp A against t0 -9 .. +2 cycles (p1 .. p99, `usb/quiet.py`). The
header's pack time (66) is ~28800 cycles (~720 pairs) and the frame was queued after it [source: fuse.inc]: the
grid holds while the CPU packs from RAM and breaks where the USB core's fetch of the frame and the loop's register
polling begin [inferred from the timing].

What changed [source]: with op 10 a = 1 the units are quiet (fuse.inc, "QUIET UNITS"; README). In a unit the CPU
packs the unit before and writes it back (RAM, caches), then reads mcycle only (disassembly reviewed: the spin loop
is `csrr mcycle / sub / bgtz`; the enable is `fence rw,rw / csrr mcycle / sw` to ChEnReg), then polls the stamp words
in RAM; everything else is in the gap. Header 52 = the quiet word (bits in fuse.inc). Simulated [make fusiontest]:
no register access, USB queue work or USB fetch inside any unit's reads; 0x41: no cache work either.

Recipe (`bandwidth/fusionradio/bench/run/fuse3.sh`, stages as fuse2.sh; image 8bc01654 in /tmp/aafuse/img, req/ the
bench/req files incl. the new opt_quiet / opt_strict / opt_gapwb / opt_legacy / opt_counter_quiet / opt_quiet_bad):
VTX on, `sh fuse3.sh start`, `q0` (op 10 refusals, 10 s), `q1` (quiet, 5 s), `q2` (the old timing in the same session),
`q5` (counter source, quiet), `restore`. About 2 minutes. Then on the PC:
- `python usb/quiet.py r_q1.bin r_q2.bin r_q5.bin`: quiet units = all, flag 16 / 32 ~0, flag 8 = host packets (the
  dead-man renewals: expect a few a second); the unit-to-unit time and M pairs/s (the cost of the gap against q2);
  the gap; start stamp - t0 spread; q5: the first data read - t0 spread (4 values wide = exact to e90's 4 cycles) and
  o per unit.
- `python fusiondec/real/slips.py r_q1.bin 60` and `natrate.py r_q1.bin`: reads before the grid moves = all 4020,
  drift at the end ~0 (q2: as p6). If q1 is still late: `q3` (0x41, no CPU RAM work in a unit), then `q4` (0x81).

### Bench q1run of 8bc01654 (the coordinator, VTX on, TUNE code=4 lo=5737000 gain=30 wait=200) [measured]

- q1 quiet: 8.815 M pairs/s (t0 step median 91484 cycles; gap 9936-12176), P 40.055; q2 the old timing 9.479 M, P
  40.141. slips.py: most units 0 drift to the end, some a one-native jump partway.
- quiet.py: flag 16 (the USB IN DMA address moved inside the unit) in 4901 of 4903 units (q5 4900); the USB wait
  1088 cycles (p1-p50), 2176 (p90-p99): it ended by the 1000-cycle stillness rule, so the core was fetching
  packet by packet as the host took them, not in one train at the transfer's start [inferred]. Host packets 0.
- Start stamp A - t0: -2.2 .. +1.4 cycles (p1 .. p90; p99 11). q5 first data read - t0: -5.7 .. -0.4 (p1 .. p90, one
  e90 tick wide: t0 + a constant is the start for ~98 % of units; p99 130); first data read - start stamp A 19 ticks
  (20 at p90). o (counter source) 0 / 1 / 2-4: 2924 / 1943 / 36: still random at a two-channel enable.
- q0 exit 4: aalab4 stops at the first refused request (0x60 first: the later options were not sent there).

### Image 46d1a267... (the USB wait to the frame's end; channel 1's enable delay): to run

The wait before the enable now ends only when the IN endpoint is idle after the queue was served, or the frame in
flight has been fetched to its end; any other transfer is waited for until complete; at most 120000 cycles (flag
32). Header 68 (quiet units) gives the USB IN DMA address as the offset in its frame at the enable and at the end
(0xffff: not a stream frame); the quiet word's wait field is now in units of 512 cycles. 0x4000 gives 8bc01654's
wait back. op 10 [13:8] enables channel 1 that many x 4 cycles after channel 0. If the core fetches only as the
host takes packets, the wait lasts most of a frame's transfer and the pairs/s drop (simulated with a paced USB: up to
~71000 cycles a gap) [inferred]: q1 measures it, q6 shows with 8bc01654's wait where the fetch stood.
Stages (fuse3.sh): start, q0 (op 10 taken / 0x8001 refused, exit 4 expected), q1 (quiet, 5 s), q6 (0x4001, 5 s), q7
(counter source, channel 1 4 / 8 / 12 / 20 / 40 / 80 cycles later, 2 s each), restore. Then `usb/quiet.py r_q1.bin
r_q6.bin r_q7_d*.bin` (flags 16 / 32, wait, header 68, M pairs/s; q7: o per delay) and `slips.py r_q1.bin 60`.

### Bench q2run of 46d1a267 (the coordinator) [measured]

q1 (the new wait): flag 16 = 0, IN DMA offset 8164 at every enable, slips.py 0 drift in every unit shown, but
6.45 M pairs/s (t0 steps 125020 median; gap ~43900 cycles, of which the USB wait ~33800 = 84 us). q6 (0x4001, the
old wait): 8.755 M, the fetch at 3584-4608 of 8164 at the enable, moved in 4901 of 4903 units. q7 (counter source):
channel 1 4 cycles later: o = 0 in 4902 of 4903 units; 8 cycles: 4901 of 4903; 40: o = 2 (4821); 80: o = 3 / 4.
Reading [inferred]: the core keeps only ~4 KiB of a transfer fetched ahead (the IN FIFO it really fills; tb1 asked for
0x840 words) and fetches the rest as the host takes packets (~48 MB/s: 4 KiB in 84 us). A frame of 8161 bytes can be
fetched whole only after the host has taken ~4 KiB of it. The fixed part of the gap is ~9900 cycles.

### Image 525537a6... (split frames, planned window, channel 1 +4 cycles, main's loop period): to run

Choices [inferred, to measure]: (1) split frames, U 2016: the second half's fetch in one planned window per unit,
the gap back to ~10000 cycles: ~8.8 M pairs/s, ~8.9 % of the time in gaps of ~25 us; (2) the same with main's loop
once in 4 units: ~4000 cycles less in 3 of 4 gaps (the bench measures main's loop: header 72 [31:24]); (3) U 992, no
window, every USB fetch in the gap: ~7.8 M pairs/s, gaps of ~25 us every ~100 us. (12-bit packing: lossy, still a
window or a long wait above 4 KiB; host-side drain: the wait is the host's 48 MB/s, already near the bus's.)
Stages (fuse3.sh): start, s0 (op 10 accepted / b 0x1100 refused, exit 4 expected), s1 (split, 5 s), s2 (split, main's
loop every 4, 5 s), s3 (U 992, 5 s), s4 (counter source, the default delay, 2 s), restore. Then `usb/quiet.py r_s*.bin`
(M pairs/s, gap, window time and reads, main's loop time, flag 32 / 8; s4: o and first read - t0) and
`fusiondec/real/slips.py r_s1.bin 60` / `r_s3.bin`: jumps, if any, only near the window's pair (header 72 / 40).

### Bench s1run of 525537a6 (the coordinator) [measured]

s1 split 8.872 M pairs/s (quiet.py: t0 step median 90460, gap 9344 median of which main's loop ~4600 cycles; window
at pair ~845, 1 read, in every unit); s2 (main's loop every 4) 8.964 M; s3 U 992 7.936 M (gap 9856, main's loop
~4350, no window, flag 16 0); 0 seq gaps / error frames. slips.py: s1 one step at the window (30-195 cycles), flat
otherwise. s3's steady "drift" was the tool: slips.py reads 2016 pairs a record, so on U 992 records half of each
"unit" is the next unit after a gap; a copy that takes k from the header (`fusionradio/usb/slipsk.py`) gives 0 drift
in 59 of 59 U-992 units (one unit 5 bins) [measured]. s4 (counter source, channel 1 +4 cycles): o = 1 in 4885 of
4903 (q2run's d1: o = 0 in 4902): fixed within an image, not across builds (the store-to-store time moves with the
code) [inferred]: take o from the stamps (engine order estimate) or the counter-source bench of the image in use.

### Why only ~4 KiB fetched ahead (offline) [inferred unless marked]

- Stock dump (chipdump/radio usb_hi, the stock FIFO1 0x300 words) [measured]: during a transfer DTXFSTS1 = 0 with
  13 packets still to send: the core fills the IN FIFO completely; the FIFO size is the fetch-ahead there.
- GHWCFG2 0x238e6850: internal DMA, dynamic FIFO sizing; GHWCFG4 0xebf0aa20: dedicated TX FIFOs, descriptor DMA
  supported; GSNPSID 0x4f54400a (core 4.00a); DTHRCTL 0x0c100020 (thresholding off); GAHBCFG 0x2e (INCR16, DMA)
  [measured]. Nothing among these limits the fetch to 4 KiB.
- tb1 programs FIFO1 = 0x840 words from 0x240 (RX 0x200, EP0 0x40, FIFO2-10 0x10, EP info at 0xb10 of 0xba8). The
  measured lead (~4 KiB = 1024 words = 8 packets of 512) then points at (a) FIFO1's synthesised maximum depth being
  1024 words (a deeper request not taking effect), or (b) a limit of 8 packets in an IN FIFO. Header 68 [31:16]
  (DTXFSTS1 at each enable) tells them apart: with split frames (piece 1 just fetched) (a) gives a few hundred words
  at most, (b) ~0x440 more; with 0xc001 (whole frames, the stall rule) (a) gives ~0 where the fetch stalls, (b) a lot.
- Neither (a) nor (b) has a register fix: no other FIFO is known to be deeper, and MPS is 512 at high speed. If
  DTXFSTS1 shows a deeper FIFO than 4 KiB that is not used, that changes. Without a fix, a unit whose frame is
  <= 4096 bytes (U 992) never needs a fetch in a unit; main's loop once in 4-8 units buys back most of the gap.

Stages (fuse3.sh, image f3fa98c0): start, p0 (PEEKs, no stream), s1b (split: DTXFSTS1 at the enables), s7 (0xc001),
s6 (U 992, main's loop every 4), s8 (U 992, every 8), [p1: PEEKs beside a running stream, only if aalab4 may run
beside aaprec], restore. `usb/quiet.py` prints the FIFO field; `usb/slipsk.py` for U 992 records.

### Chain B's level and the endless step (2026-12-16, coordinator's findings) [measured unless marked]

- Lab gain 68 clipped both chains (usb/amp.py: s1a / q1a / q6a |z| median ~136, 33-37 % of reads at a rail; A and B
  equal there because both sit at the rails). fuse3.sh now tunes with gain LG (default 48).
- Live record p7 rec_fusedual.bin (engine AGC, unclipped): |A| median 38-69 per unit, |B| 5-37, the B / A ratio moving
  from -21 to -6 dB over the record: not a fixed scale (a fixed tap shift would give one ratio) [measured]; a weaker
  or fading antenna B, or a scale plus fading [inferred]. Stage b1 decides: mode 61 plain and with the chain swap
  (BB+0x208 bit 2) at the same gain: if B's small level moves to e78 with the swap it is the antenna (or its chain),
  if it stays at e74 it is the tap.
- Either way the remedy that needs no new radio code is each chain's own gain: BB+0x014 byte 0 is the e74 chain's code,
  byte 1 the e78 chain's (KB REGISTERS, fwdeep); on the ordinary step every restart reloads both from the one hint,
  on the endless step the written bytes stay. The engine now runs mode 61 on the endless step (es_want) and counts
  each antenna's level from the AAP1 frames (aa_fusion_amp -> pa_sum), so AA_PG=1 (floor) / 2 (equal) give antenna B
  its own counts in mode 61 as in mode 59 [source; untested on the unit].
- Stages e0 / e1: mode 61 on the ordinary step (control) and on the endless step entered by hand (0x980 = 1 un-held,
  30-50 ms, 0x980 = 0x6538 un-held; a held 0x980 write ends it). The image needs nothing for it: STREAM 61's start does
  no held restart (no hold_engines / 0x980 in fuse.inc) and POKE is served between units [source].
