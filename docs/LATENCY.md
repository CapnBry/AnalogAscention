# Latency and CPU: where the time goes, and whether the GPU or NPU can help

## Summary (current figures)

"Latency" on this page is **capture to HDMI output**: from the moment the radio sampled a picture line to the moment
the display controller sends that line out of the HDMI port, from the receiver's own time stamps and the display's
vblank times. The camera before it and the screen after it come on top; a glass-to-glass measurement has not been
made yet.

<p align="center"><img src="images/chart-latency.png" width="680" alt="Latency per display mode"></p>

| Display mode | Capture to HDMI out | Measured |
|---|---|---|
| TEAR-FREE, Refresh Sync off (release default) | 19 - 36 ms, depending on the slowly drifting phase between camera and screen | box, 720p59.94, 2026-11-26 |
| LOWEST DELAY, Refresh Sync off | about 10 ms mean; a tear line wanders through the picture | box, 2026-11-26 |
| TEAR-FREE, Refresh Sync on | 21.0 - 21.8 ms (top to bottom row) on the standard path; 22.4 - 23.2 ms on DMA wide | box, 1080p59.94, 2026-12-05 |
| LOWEST DELAY, Refresh Sync on | 4.4 ms mean, tears in about 0.3 % of refreshes | box, 2026-11-27 |
| TEAR-FREE, Refresh Sync on, PAL camera at 50 Hz / at 100 Hz | 25.5 ms / 20.1 ms mean (DMA wide) | box, 1080p, 2026-12-08 ([HDMI screens](#hdmi-screens-the-mode-from-the-edid-2026-12-08)) |
| TEAR-FREE, glasses at a fixed 120 Hz, PAL camera | 21.0 ms mean (judder) | box, 1080p, 2026-12-08 |
| LOW DELAY, Refresh Sync on, PAL camera at 50 Hz | 5.9 ms median | box, 1080p, 2026-12-08 |
| **Display by the screen** = LOW DELAY, Refresh Sync in step (default where Refresh Sync runs, since 2026-12-17) | 2.2 ms median, 2.6 ms p99 | box, 1080p50, PAL, fast decoder, 2026-12-16 ([below](#display-by-the-screen-and-low-delays-margin-2026-12-17)) |
| LOWEST DELAY, Refresh Sync in step | 1.7 ms median; a rare captured frame mixes two fields | box, 1080p50, PAL, fast decoder, 2026-12-16 |
| TEAR-FREE, Refresh Sync in step | 22.7 ms median | box, 1080p50, PAL, fast decoder, 2026-12-16 |

- The receiver's own processing (radio to USB, demodulation, tracking) is about 2 ms; the rest is waiting for the
  display. That is why Refresh Sync, which moves the screen's refresh to just after each field is ready, matters
  more than any speed-up in the decoder.
- Refresh Sync is hidden and off in 0.1.0-beta4 (one monitor flickered with it). On the development branch it is on
  by default with a gentler lock that changes the HDMI frame length by one line at a time ("the lock's styles"
  there).
- The DMA path costs about 1.4 ms more than the standard path in TEAR-FREE with Refresh Sync, mostly a larger
  safety margin because its fields arrive less regularly.

The rest of this page is the measurement log the figures come from, oldest study last.

Study of 2026-11-26 on the reference box (and the changes made from it: next section) (Caddx Ascent VRX Pro: RK3568, 4 x Cortex-A55 at 1.99 GHz, Mali-G52,
RKNPU), repository build of that night, tuned to 5740 MHz, **transmitter off: no signal**. The receiver then shows
snow on its free-running raster, but every stage still runs at full rate (2622 USB frames a second, 15 700 lines and
60 fields a second), so the pipeline's own delays can be measured. What depends on a real picture is marked; the
tracker's locked path was measured on a recording with a real picture replayed on the box.

Every number is labelled: **measured** (on the box, this date), **replay** (a recording with a picture, replayed on
the box's CPU), **model** (a calculation from measured inputs, checked against a measurement where one exists), or
**estimated** (reasoning, not measured).

"Latency" here is **capture to HDMI output**: from the moment the radio sampled the last part of a picture line to
the moment the display controller sends that line out of the HDMI port. The camera before it and the screen after
it come on top (see "To confirm with a camera").

## Display by the screen, and LOW DELAY's margin (2026-12-17)

**The default.** While no Display has been picked in the menu (a fresh install; the stored `display` stays 0,
TEAR-FREE), the receiver chooses by the screen: **LOW DELAY where Refresh Sync runs at the camera's rate**, whole
fields (TEAR-FREE) everywhere else. The rule is `mp_by_screen` in `app/modepick.c` (tested on the PC,
`app/tests/byscreen_test.c`): the screen's EDID read, the output rate automatic, the mode in use flagged for Refresh
Sync (`mp_flags`, which folds in the Refresh Sync setting) and in the camera's rate class. So the capture card, TVs and
monitors with a 50-and-60 Hz range or VRR get LOW DELAY; a fixed output rate (120 Hz), no EDID, Refresh Sync OFF and
glasses with fixed rates get TEAR-FREE, exactly as before. LOWEST DELAY is never chosen by the screen: it stays a menu
choice. A Display picked in the menu is kept from then on (a marker file next to the settings, also when the pick
was TEAR-FREE). While LOW DELAY is chosen by the screen it is TEAR-FREE until Refresh Sync is in step, as always.
`AA_DISPLAY_AUTO=0` turns the choice off (TEAR-FREE as before); `AA_DISPLAY_AUTO=1` is the bench's earlier variant
(LOWEST DELAY while Refresh Sync is in step).

**The fast sizing** (`AA_LOW_FAST`, on by default; `AA_LOW_FAST=0`: the classic sizing). The fast decoder hands rows
out 0.42 ms (p50) / 0.55 ms (p99) after they were on the air, and raced at 1080p50 a field's latest row fell at most
0.81 ms behind its first rows' usual place, so the classic 2 ms floor and 1.5 ms start edge left a millisecond unused.
Under the fast sizing: floor 1 ms (`AA_LOW_MIN_US`), the start window's early edge the margin less 0.4 ms within
0.6 .. 1.5 ms (`AA_LOW_START_US`), 3 ms to start from (`AA_LOW_INIT_US`), following after 100 fields (`AA_LOW_NMIN`),
and Refresh Sync's margin moved toward it from the start (20 us a refresh).

**What may enter the margin.** After one channel blip on the bench the margin sat at its 10 ms limit for the 72 s of
its window (11 ms instead of 2.2): Refresh Sync's gentle lock keeps its rate for 3 s and stayed "in step" through the
blip, and the breaking picture's fields read 5 - 10 ms of lateness. A field's lateness now counts only from a steady
picture (`app/lowmargin.c`, tested in `app/tests/lowmargin_test.c`): nothing for `AA_LOW_QUIET_MS` (1000) after a
disturbance - a first row that jumped more than `AA_LOW_JUMP_US` (1000) from the last fields' median, field numbers
missing, the display mode or the field standard changed, the picture's lock lost (NO SIGNAL), Refresh Sync on and not
in step - and each field is held back `AA_LOW_HOLD` (5) fields and dropped at a disturbance (the first fields of a
fade). The history is kept, so after a channel change, pit mode, a lost signal or a mode change the margin is the one
from before at once. The margin is the most of the last `AA_LOW_WIN` fields (1500 = 30 s at 50 Hz under the fast
sizing; 3600 = 72 s classic): a real stall of the receiver in a steady picture lifts it, and it comes down by itself
one window later. Replayed on the bench run's own records (`AA_LATDBG`): the blip run asks 1.0 - 1.2 ms throughout
instead of 10 ms from the blip on; steady runs are unchanged. The display report counts what was kept out
("margin window N fields, D disturbances kept out").

**Measured** (box, 1080p50, a PAL camera on the air, the fast decoder, capture to HDMI out from the receiver's stamps
with `AA_LATDBG=1`, rows 60 .. 259 of the field, the HDMI capture card as the screen and the tear check with
`AA_FIELD_MARK=1`; one capture card, 2026-12-16):

| Display | Capture to HDMI out | Frames |
|---|---|---|
| By the screen: LOW DELAY, Refresh Sync in step | 2.2 ms median, 2.6 ms p99 | no strips |
| LOWEST DELAY (menu), Refresh Sync in step | 1.7 ms median | a rare frame mixes two fields (thin strips in 0.39 % of captured frames) |
| TEAR-FREE, Refresh Sync in step | 22.7 ms median | whole fields |
| Whole fields at a fixed 120 Hz | 20.1 ms median, 28.2 ms p99 | whole fields (judder) |
| LOWEST DELAY forced on a fixed 120 Hz | | a seam in 41 % of captured frames |

Not tested yet: an NTSC camera, a real TV, real 120 Hz glasses; the screen's own delay comes on top.

## HDMI screens: the mode from the EDID (2026-12-08)

AR glasses went dark with Refresh Sync (Thinkrar Aria, XREAL Air 2), and one XREAL shows only exactly 60, 90 or
120 Hz (black at the 59.94 Hz of an NTSC camera and the 50 Hz of a PAL one). Since 0.1.0-beta7 the receiver reads
the screen's EDID (`app/edid.c`: the base block, the CTA-861 extension with its detailed timings, VICs, HDMI and
HDMI Forum blocks, FreeSync, and DisplayID) and picks the mode with the least delay **among the modes the screen
lists**, with Refresh Sync only where the screen says it follows a changing frame length.

The screen is put in one of three classes:

- **VRR**: a FreeSync range or an HDMI 2.1 VRR range (HF-VSDB). Refresh Sync on the modes inside the range.
- **Multisync**: a range-limits descriptor over 50 and 60 Hz, and modes of both families at that size (a TV, a
  monitor, the capture card). Refresh Sync on.
- **Fixed rates**: everything else (the glasses in `app/tests/edid/`). Refresh Sync only on a detailed timing at
  the camera's own rate (59.94 or 50 Hz, within 0.05 %); 59.94 / 119.88 Hz, which the kernel adds next to every
  CTA 60 / 120 Hz mode, are not chosen automatically there, since only the listed rates are known to work.

Among the modes it may use, AUTO (TEAR-FREE) takes the one with the least modelled delay (`mp_model_us`, fitted to
the measurements below) at the screen's preferred size (1080p, then 720p, at most 1080p on the VRX Pro); a mode
that is not a multiple of the camera's rate (judder: some fields shown longer) counts 6 ms worse. LOW DELAY keeps
the camera's own rate with Refresh Sync where it can (it needs the lock), LOWEST DELAY always. A manual mode, and
Refresh Sync ON / OFF, are as set; without an EDID, everything is as before (`AA_HDMI_AUTO=0`: as before too).

Measured on the box (DMA wide, PAL camera on the air, 1080p, TEAR-FREE unless said, capture to HDMI out from the
receiver's stamps, `AA_LATDBG=1`, rows 20 .. 300 of the field; the 100 / 120 Hz modes were sent to the capture card,
which takes them although its EDID does not list them, with the EDID of a screen that does, see "on the bench"):

| Mode | Median | Mean | Top row - bottom row (median) | p99 | Notes |
|---|---|---|---|---|---|
| 50 Hz + Refresh Sync | 25.5 ms | 25.5 ms | 25.1 - 25.8 | 26.3 | the capture card's AUTO; 25.7 ms again in a second run |
| 100 Hz + Refresh Sync | 19.8 ms | 20.1 ms | 24.7 - 17.3 | 24.9 | lock "every second refresh" |
| 120 Hz fixed | 20.9 ms | 21.0 ms | 26.3 - 17.7 | 29.9 | judder (fields shown 2 and 3 refreshes) |
| 100 Hz fixed | 27.4 ms | 27.8 ms | 32.3 - 25.0 | 33.0 | one phase; any phase gives 18 - 28 ms, mean about 23 |
| 60 Hz fixed | 29.1 ms | 29.2 ms | 29.8 - 27.8 | 38.8 | judder (one field in five shown twice); the phase sweeps |
| 50 Hz fixed | 35.1 / 26.4 ms | | | | two runs, two phases; any phase gives 23 - 43 ms, mean about 33 |
| LOW DELAY, 50 Hz + Refresh Sync | 5.9 ms | 5.9 ms | | 6.6 | 100 % of fields raced, 1 of 2814 with late rows |

- A double rate shortens the scan-out: the bottom of the picture leaves the port 8 ms sooner at 100 Hz than at
  50 Hz; the top row waits the same. Mean 20.1 against 25.5 ms.
- With fixed timing the wait for the next refresh is anywhere from the margin to a whole refresh, fixed for a
  while (camera and screen drift slowly); that is what Refresh Sync removes. At 120 Hz a refresh is short, so the
  fixed 120 Hz mode of the glasses is about as quick as 100 Hz with the lock, at the price of the judder.
- The model (`app/modepick.c` `mp_model_us`, mid row: 1.95 ms + half a field + the wait + 0.52 refresh; the wait
  3.15 ms with the lock, 0.7 ms + half a refresh without) gives 25.5 / 20.3 / 21.2 / 22.9 / 29.7 / 33.1 ms for the
  rows of the table, within 0.5 ms of the means. For NTSC (59.94 Hz fields) it gives 59.94 Hz + lock 22.1, 119.88 Hz
  + lock 17.8, 120 Hz fixed 19.5, 90 Hz fixed 22.3 (judder), 60 Hz fixed 28.0 ms (not measured: the bench camera is
  PAL; 59.94 Hz + lock measured 22.4 - 23.2 ms on 2026-12-05).

The order AUTO follows, then (the first the screen lists at the size):

| Camera | VRR / multisync screen | Screen with fixed rates (glasses) |
|---|---|---|
| NTSC | 119.88 Hz + lock, 120 + lock, 59.94 + lock, 60 + lock, 90 (judder) | 120 fixed, 59.94 + lock if it lists that detailed timing, 60 fixed, 90 fixed (judder) |
| PAL | 100 Hz + lock, 50 + lock, 120 (judder), 60 (judder) | 100 fixed, 50 + lock if it lists that detailed timing, 120 fixed (judder), 50 fixed, 60 fixed (judder) |

So nobody gets more delay than before: the capture card and TVs keep the camera's rate with the lock (or gain the
double rate where they list it); glasses get their own fastest listed rate, which is 120 Hz on the XREAL and Rokid
Max EDIDs we have (about 19.5 ms NTSC / 21 ms PAL against 22.1 / 25.5 ms for the camera's rate with the lock that
they cannot show), and exactly 60 Hz only on glasses that list nothing else.

On the bench (2026-12-08): the fpvOS kernel (6.12, Rockchip vendor HDMI driver) accepts a debugfs
`edid_override` but its HDMI driver does not use it (the connector's EDID and modes stay the screen's), and
`drm.edid_firmware` should go the same way (the same path in the kernel; not tried). `AA_EDID_FILE=PATH` (bench only) therefore puts an EDID in place of the
screen's inside the receiver and adds the modes it lists from a kernel mode with the same totals (1080p120 from
1080p60 at twice the clock): the choice, the menu and the HDMI output then run as for that screen. Real VRR
signalling (FreeSync's infoframe, HDMI 2.1 VRR) is not available on the RK3568's HDMI 2.0 output with this kernel
(debugfs `vrr_range` 0 - 0); FreeSync over HDMI would need the receiver to send AMD's vendor infoframe itself, not
tried.

## Low delay: rows ahead of the beam

Display: LOW DELAY (experimental, 2026-12-06; `app/main.c` "LOW DELAY"; TEAR-FREE stays the default). Measured on
the box with a camera on the air (Sample path DMA with diversity, STREAM mode 59, C/N 31 dB, 1080p at 59.94 Hz,
`AA_LATDBG=1`, capture to HDMI output, medians):

| Display | top row | bottom row | p99 | tears |
|---|---|---|---|---|
| TEAR-FREE (whole fields, Refresh Sync) | 25.8 ms | 26.5 ms | 26.9 ms | none (600 of 600 captured frames show one field) |
| LOW DELAY | 11.6 ms | 12.3 ms | 12.9 ms | none (960 of 960 captured frames show one field; 0 rows late in 8480 fields) |
| LOWEST DELAY | 6.1 ms | 6.8 ms | 22.7 ms | rows late in 3.5 % of fields; 8 of 480 captured frames show two fields |

Where TEAR-FREE's 26 ms go in this mode: capture to the row's callback 3.4 ms, the rest of the field 15.4 ms, the
field's end to the vblank 6.3 ms (the flip margin follows the fields' lateness: 5.4 ms here), vblank to the top row
0.6 ms. LOW DELAY removes the 15.4 ms and the flip margin, and pays a margin of its own.

**How.** A field's rows are written into the buffer on screen as they come, as LOWEST DELAY does, but placed so that
each refresh still shows one whole field: every row is written after the beam passed it in one refresh and before it
arrives there in the next. Refresh Sync holds the display in step with the camera (same gentle steps: at most one
line of frame length a refresh), with the top row a margin ahead of the beam. The time from each row's write to the
beam's next arrival is measured (vblank time, the mode's timing, the picture's place on screen). A field is raced
only while the last five fields' first rows sit in the safe window; otherwise it is shown whole at its end, as
TEAR-FREE does, and the change between the two is made at a field's first row into the buffer of the last whole
field. So before the lock is in step, without Refresh Sync, on a screen at another rate, with the picture zoomed or
upside down, LOW DELAY is TEAR-FREE.

**The margin.** A row that comes later than the margin shows the field before in its place for one refresh (a strip,
counted as "rows late" in `app: display: ...`). The margin therefore follows how far a field's latest row falls
behind the usual place of its first rows: the largest of the last minute's fields plus 0.5 ms, 2 .. 10 ms
(`AA_LOW_Q`, `AA_LOW_GUARD_US`, `AA_LOW_MAX_US`; `AA_LOW_MARGIN_US` fixes it). On mode 59 today that is 7.5 .. 8.9 ms,
because of the pipeline's tail, not its median: the third worker shares cores 0 and 3 with the real-time reader and
tracker, 10 % of the frames go through it at 2.2 ms instead of 0.4, about once a second one takes 7 .. 10 ms, and
the tracker takes frames in order (capture to row: median 3.0 ms, 99.9 % within 9 ms). Every millisecond taken off
that tail comes off LOW DELAY's latency by itself. Making that worker real-time (`AA_DMA_W3RT`, a test) starves
the reader instead: drops, not kept.

**Checked** (capture card, a bar whose level is the field's count, `AA_FIELD_MARK=1`: one level from top to bottom
= one field): 141 s locked with 0 rows late, 0 drops and every captured frame whole; the same through the menu
opened and closed, a recording started and stopped (1196 pictures, 0 fields not taken), Refresh Sync switched off
(whole fields while the phase drifts) and on again; the frame length never moved by more than one line a refresh
(about 2 changes a second). A channel change disturbs the picture for the 2 - 3 s it takes in any display mode. Not
yet judged by eye on the monitor, and the capture card samples one refresh in six.

## After the changes (2026-11-26, later that night; measured on the snow, no signal)

The study below led to four changes in `app/` (nothing in the engine; a replay of `ls12.bin` (`ls8`, `ls9`, `ls12`: raw stream recordings of a real picture, made with the receiver's
`/tmp/analogascention-rec` hook and kept with the research notes) gives byte-identical
fields before and after). The snow is a fair stand-in for a camera here: its raster free-runs at a steady 60.054 Hz
(262 lines), 0.19 % faster than a 59.94 Hz display and 0.09 % faster than a 60 Hz one. All numbers below: measured
with `AA_LATDBG=1`, 90 .. 120 s per run, buffer contents tracked from the records.

1. **Flip thread** (`app/main.c`): three picture buffers (on screen, committed, being filled); a field is never copied
   into a buffer that is on screen or committed. The display thread wakes 0.7 ms before each vblank
   (`AA_FLIP_LEAD_US`) and commits the newest complete field; a field overtaken before that is dropped, a refresh
   without a new field repeats one (both counted, on `-v` every 10 s and at exit: `app: display: ...`). The thread
   runs on core 0 at real-time priority 11 (above the tracking thread; a few tens of microseconds twice a refresh):
   on core 3, among the USB reader and its interrupts, one commit in ten issued 0.4 ms before the vblank missed it;
   on core 0 none in 7244 at 0.7 ms. A **guard** stops the drop / repeat bursts while the fields' phase drifts across
   the deadline: within 1.2 ms of it (`AA_FLIP_GUARD_US`) fields are consistently held to the next refresh, so a beat
   costs one drop (or one repeat), not a burst; the price is one refresh more for the fields in that 1.5 ms band
   (about 9 % of the beat, ~1.5 ms on average).
2. **Lowest-delay mode writes the colour**: the chroma row of each pair as its even line comes, the same rows the flip
   mode copies (replays of ls12 / ls8 / ls9 with colour: 164 fields, 0 chroma rows and 0 luma rows differ between
   "at the line" and "at the end of the field"). Mirror and upside-down now also apply in this mode (as in flip
   mode); the bob blend does not (the row below is not there yet).
3. **HDMI mode by the standard** (since 2026-11-27 the size is chosen too, and the lock below works in any mode:
   "Display mode, hot-plug and the lock in any mode" further down): 1280x720 at 59.94 Hz at start (NTSC is the default), 50 Hz on a PAL picture locked
   for a second, back to 59.94 on an NTSC one; only modes the sink lists (`-R N` holds N Hz, `AA_MODE_BY_STD=0` keeps
   the first mode of the size, as before). The mode found at start is put back on exit (logged: `drm: back to
   1280x720 at 60.000 Hz: ok`). The menu plane and the video plane's place and aspect survive the modeset (plane state
   read back with `drmprops` after 59.94 -> 60 -> 50 -> 59.94 Hz). If the receiver crashes, the mode switch script
   starts fpvOS's program, which always makes its own full modeset (kestrel-gnd `display/kms/drm.c`: its mode picked
   from the sink's list, committed with `DRM_MODE_ATOMIC_ALLOW_MODESET`); that also rewrites the frame length
   register below.
4. **Display lock**, opt-in: `AA_VSYNC_LOCK=1` (while a picture is locked) or `=2` (also on the snow, for tests). The
   VOP2 frame length through the board's `frame_length` hook (`app/boards/ascent_vrx_pro.c`: VP0 `DSP_VTOTAL_VS_END`
   with the immediate bit, through `/dev/mem`, with kestrel-gnd's checks: only on RK3568 / RK3566, only over a value
   that is the mode's, the mode's own value back with the bit clear). Each refresh: the median of the last 15 phase
   errors, lines = the rate difference (a regression over 2 s of field times) + 0.1 x the error + an integral, at
   most 3 lines a frame (`AA_VSYNC_MAXLINES`, never more than 0.5 % shorter), written only in the first half of a
   frame. The vblank is put where the top row is scanned out 1.3 ms after it was written (lowest-delay;
   `AA_VSYNC_MARGIN_US`), or where a field is complete 1.8 ms before the commit deadline (flip;
   `AA_VSYNC_FLIP_MARGIN_US`). Released (mode's value, then the driver's own) after 0.5 s with nothing to follow,
   before a modeset (and taken again after it), and on exit; no `/dev/mem` or another SoC: logged once, unlocked.
   Register read with `devmem` after every run: `0x02EE0005`, as the driver set it; `AA_VSYNC_LOCK=1` on the snow
   (no picture): 0 writes.

| Snow, capture -> HDMI out, all rows | Display | Fields never shown | Refreshes repeating | Tears in the picture | Mean | p10 .. p90 | max |
|---|---|---|---|---|---|---|---|
| Flip, before | 60 Hz | 46 % | 46 % | 0 | 34.2 ms | 21.6 .. 47.7 | 68 |
| Flip, after | 60 Hz | **0.083 %** (the rates force 0.09 %) | 0 | 0 | 29.5 ms | 22.9 .. 35.9 | 38.0 |
| Flip, after | 59.94 Hz | **0.19 %** (the rates force 0.19 %) | 0.01 % | 0 | 29.2 ms | 22.5 .. 35.8 | 38.0 |
| Flip, after, lock on | 59.94 Hz | 0.02 % (pull-in) | 0.02 % | 0 | **21.1 ms** | 20.6 .. 21.4 | 37.9 (pull-in) |
| Flip, after, lock on | 60 Hz | 0.13 % (pull-in) | 0.13 % | 0 | 20.6 ms (flip margin 1.3 ms) | 20.1 .. 20.9 | 37.7 |
| Lowest delay, before | 60 Hz | - | - | 6.4 % | 10.4 ms | 3.6 .. 17.0 | 22 |
| Lowest delay, after | 59.94 Hz | - | - | 6.2 % | 10.3 ms | 3.7 .. 16.9 | 19.7 |
| Lowest delay, after, lock on | 59.94 Hz | - | - | **0.10 %** (pull-in) | **3.75 ms** (top row 3.35, bottom 4.10) | 3.3 .. 4.1 | 20.4 (pull-in) |
| Lowest delay, after, lock on | 60 Hz | - | - | 0.33 % | 3.72 ms | 3.3 .. 4.1 | 20.2 |

The lock pulls in within 0.7 .. 2.0 s; after that the phase error (median of 15 fields) stays within -0.34 .. +0.37 ms
(p1 .. p99; mean |error| 0.11 .. 0.13 ms), with -3 .. +1 lines a frame (the snow needs -1.43 lines a frame on the
59.94 Hz mode, -0.69 on the 60 Hz one), about 7 register writes a second. A modeset (rate change) under the lock costs
about ten dropped fields while it pulls in again. In the lowest-delay mode the rows are written 0.6 .. 2.8 ms (p1 ..
p99) before they are scanned out; the top row is written last relative to its scan, the bottom row has 0.75 ms more.

Flip mode without the lock is 2.6 ms slower on average than an ideal flip that commits every field the instant it is
complete (26.6 ms): the commit lead (0.7 ms against the hardware's 0.17 ms) and the guard. With the lock on there is no
beat, so neither costs anything.

**Field display and the "1 pixel vertical jump"** (2026-12-03; `app/fieldout.c`, PICTURE > SCREEN > Field display).
The decoder counts each field's rows from its first equalising pulse and stores the long field (NTSC 263, PAL 313
lines) one row up; by the standard's timing row r of the long field then lies half a picture line below row r of the
short one, in both standards. The camera and the flight controller's OSD chip (AT7456E) count lines from the end of
the vertical sync instead. Measured on the decoder's own fields of the owner's recordings (long field against the short
one before it, in field rows): NTSC (E1 f1 / a1 / b1 / p1) OSD -0.02, camera -0.50 .. -0.60 with a +-0.3 row wobble of
about 5 Hz against its own sync; PAL (X1 rf / rb / rp, XL1, XL2) OSD -1.00, camera -0.79 .. -0.93 (PAL's five-pulse
sequences: the end of the sync falls on the other half of a line, the long field's content one row higher). So:

- STEADY OSD (fields on the same rows): the OSD is still; the NTSC camera picture jumps 1.5 px of a 720-line screen at
  30 Hz; in PAL the long field is moved down a row so the OSD is still there too (before, everything jumped 2.5 px).
- STEADY PICTURE (bob: long field half a row lower): NTSC camera still on average but its wobble shows, the OSD jumps
  1.5 - 2 px; PAL picture and OSD jump 0.5 - 1 px (camera and OSD are not where the standard puts them).
- No placement of one field at a time keeps both still: the OSD and the camera disagree by half a row in NTSC.

STEADY (the default) shows each new field woven with the one before (long field on the odd rows of a 480 / 572-row
frame, the true heights): still parts are a full frame and do not move whatever the camera and the OSD chip do; no
field of delay is added (the newest field is shown the moment it is complete, as before). Where the two fields
disagree (motion) a woven pixel would comb, so each missing row's pixel is taken from the field before only while it
lies within t0 levels (6) of the range of the newest field's pixels above and below it; t0 + 16 out the mean of those
two is taken, blended between (`fo_weave_row`, NEON: about 20 instructions for 16 pixels). A field whose predecessor is not
the field before it (a drop, the other standard, the first after a mode change) is shown alone, interpolated.

Offline (`app/tests/fieldout_test` replaying a recording through the decoder and each mode as the receiver fills its
plane; `tools/field_jitter.py planes`: each plane scaled to 720 lines bilinear as the VOP does, the vertical shift
between consecutive pictures of the OSD text and of still edges, mean |shift| in px of a 720-line screen; comb: how
far rows stick out of both neighbours where the scene moves, levels):

| recording | STEADY OSD: OSD / scene / comb | STEADY PICTURE | STEADY |
|---|---|---|---|
| NTSC E1 f1 (still) | 0.01 / 1.00 / 10.0 | 1.84 / 0.86 / 5.4 | 0.01 / 0.27 / 2.6 |
| NTSC E2 p1 (motion) | 0.21 / 0.91 / 9.3 | 1.58 / 0.74 / 4.9 | 0.22 / 0.28 / 3.1 |
| NTSC D1 b1 (motion) | 0.01 / 0.84 / 10.4 | 1.86 / 0.86 / 5.6 | 0.05 / 0.30 / 2.7 |
| PAL X1 rf (still) | 0.01 / 0.51 / 12.3 | 0.88 / 0.44 / 7.3 | 0.04 / 0.03 / 2.6 |
| PAL X1 rb (still) | 0.03 / 0.74 / 11.1 | 0.85 / 0.50 / 6.6 | 0.05 / 0.16 / 2.6 |
| PAL S1 f1 (noisy) | 0.23 / 0.93 / 9.2 | 0.93 / 0.45 / 5.0 | 0.24 / 0.23 / 3.1 |

(The NTSC scene's 0.27 px left in STEADY is the camera's own wobble; plain weave 0.25 px with comb 4 - 9; the comb of
the one-field modes is the picture's own detail, bigger as each row stands for two lines.) Synthetic fields
(`make apptest`): an interlaced NTSC camera with an OSD on the same line count, a PAL camera and OSD counting from the
end of the sync, a moving bar: STEADY 0.00 / 0.00 px, comb 0.2 - 0.3 (plain weave 22.8).

Cost: the plane gets twice the luma rows (480 / 572 instead of 240 / 286; the chroma as before) and the missing rows
are computed: PC (x86) 0.37 - 0.46 ms a field against 0.04 for the one-field modes; aarch64 under qemu the NEON kernel
0.79 against 1.35 ms in C (bit-identical). On the box the one-field copy took 0.20 ms median (0.43 max); STEADY is
estimated at 0.5 - 0.8 ms, measured in the `-v` report (`field copy (STEADY) ... ms mean, ... max`), well inside a
16.7 ms field and on the tracking thread as before. The field before is kept in cached memory (the plane is uncached:
written once, never read). LOWEST DELAY: each row as it comes, the missing rows from the field before; the field's
parity there is the one before's other.

Recordings keep both fields on the same rows (as STEADY OSD, with the PAL long-field row): a recording of woven frames
(NTSC's 480 rows are the recording's own height) would need the field before in the recorder and twice its copy.

Debug: `echo "fields N" > /tmp/analogascention-cmd` (with `AA_DEBUG_HOOKS=1`; 0 STEADY OSD, 1 STEADY PICTURE, 2 STEADY,
-1 back to the menu's) switches for the run; the hook file `bob` forces STEADY PICTURE; `AA_STEADY_T0` sets t0.

Dropped or repeated fields: each field's placement goes into its own buffer, so it follows the field that is shown,
repeated or not. With the display lock there are none; without it one per beat.

**To confirm with a camera** (transmitter on, the receiver started as usual; the switches are environment
variables of the receiver, or files with `AA_DEBUG_HOOKS=1`):

1. Default (flip mode, 59.94 Hz): the screen and any capture device take 1280x720 at 59.94 Hz (start-up log `drm:
   1280x720 at 59.940 Hz`); a still scene shows no vertical jump; `-v` every 10 s: `dropped` stays near 0 and
   `refreshes without a new field` near 0 over minutes (a camera's crystal against the display: one per few minutes).
2. Lowest-delay mode (menu Display, or `touch /tmp/analogascention-lowlat`): colours as in flip mode; a slow tear line
   wanders through the picture every 16.7 s (it is the unlocked mode's nature).
3. `AA_VSYNC_LOCK=1` in both modes: log `app: display lock: in step` within about 2 s of the picture locking; the
   screen must keep its picture (no blanking, no "no signal") while the frame length moves by a line or two; in the
   lowest-delay mode no tear at all; on losing the picture `released`.
4. A PAL camera: after a second locked, `display to 50.000 Hz` (the screen blanks for a moment, once); back to an NTSC
   one: `59.940`.
5. The LED test (below) in four settings: flip / lowest-delay, each with and without `AA_VSYNC_LOCK=1`; expected
   capture -> HDMI out ~29, ~10, ~21 and ~3.7 ms, plus the camera's and the screen's own delay.

Not on by default yet: the display lock. It writes a display-controller register through `/dev/mem`, and whether a
given screen keeps its picture while the frame length changes line by line has only been seen on the capture device
this box drives (it reported no error; nobody looked at a picture). kestrel-gnd keeps its Refresh Sync off by
default per screen for the same reason. Once confirmed on the screens in use, it could become a menu row (see the
report: a `ui/` change).

## Display mode, hot-plug and the lock in any mode (2026-11-27)

Written after a day on the box with a monitor instead of the capture stick (ASUS VG27AQ5A: 2560x1440 at 59.951 Hz
native, 1080p at 60 / 100 / 120, 720p60); the logic tested on the PC (`make apptest`), then on the box on 2026-11-28
with a camera (results at the end of this section; the box scripts are in the project's session notes of 2026-11-27).

**What the box showed.** (1) The kernel kept the stick's EDID and modes for an hour after the cable went to the
monitor: a restart of the receiver (a forced probe, `GETCONNECTOR` with no mode array, as DRM master) and `detect` in
sysfs did not refresh it, a direct DDC read showed the monitor, `off` then `detect` (written to the connector's sysfs `status`) did.
(2) With `-W 2560 -H 1440` flip mode ran (menu plane 2560x1440), but `AA_VSYNC_LOCK=1` sat at "pulling in, error
+4.34 ms, -1 lines" for the whole run, the flip guard's phase constant at +2.5 ms; the same binary at 720p was in step
within a second.

**Why the lock sat there (from the code; confirmed in the model, not yet on the box).** A constant phase means the
display ran at the camera's rate, so the lines a frame averaged the rate term; the proportional term (0.1 x 4.34 ms =
38 lines) must then have been cancelled by a rate term about 38 lines too low: the camera's period estimate Fh about
430 us (2.6 %) short, ~16.25 ms instead of 16.68. The old estimate was a regression of the reference times against
period counts made by rounding with *its own previous value*: once off by more than half a period over the 2 s
window (0.4 %), it reproduced itself (any Fh is then nearly a fixed point), and its sanity range was +-10 %. In the
model, a picture locking after the snow (a phase jump in the references) left 2 runs of 40 at 720p with the estimate
stuck at 16.49 ms and the error constant at +1.5 ms; started at 16.25 ms it never recovered, at 720p or 1440p. The
integral could not absorb it: it ran only within 2 ms of error and was clamped to 2 lines (44 us a frame at 720p,
22 us at 1440p). Nothing else in the old loop is mode-specific: the frame register is written as the mode's own
vtotal and sync (generic; 0x02EE0005 at 720p, 0x05C90005 expected at 1440p), the errors and gains are in time and
turned into lines with the mode's line time, and the target has no 720p constant. The old loop did not handle an
integer ratio: at 1080p120 its rate term was a whole refresh (8.3 ms) and the lines sat at +3 for good. What the
status line showed as "camera field" in that 1440p run would settle it: ~16 230 .. 16 270 us confirms this.

**The lock now** (`app/vlock.c`, logic only, the receiver and the PC model run the same code):

- Fh: the periods between consecutive references counted against the standard's nominal period (16 683.3 / 20 000
  us; right for any camera within 25 %), a regression over 2 s, kept only within 1 % of nominal. It cannot hold a
  wrong value.
- N = refreshes per field (round(Fh / frame)): 1, or 2 at 119.88 / 120 Hz in flip mode (the field goes up at every
  second vblank: the wanted vblanks recur every Fh / N, so any vblank can be the one). The lowest-delay mode with N > 1,
  a rate that is neither the camera's nor a multiple (50 Hz with NTSC), or a rate difference beyond 70 % of the
  limits: refused, logged once, a short note in the menu's hint line.
- The error: each of the last 15 references' wanted vblank wrapped against the vblank just passed by Fh / N, the
  median (re-evaluated every refresh: the corrections already made are in it, no lag from the median).
- Lines = (rate term + 0.1 x error + integral) / line time, all in time. Limits by the mode: at most 0.4 % of the frame
  longer (at least 3 lines: 3 at 720p, 4 at 1080p, 5 at 1440p, 9 at 2160p; `AA_VSYNC_MAXLINES` overrides), shorter the
  same but never more than 0.5 % (kestrel-gnd's bound); written only in the first half of a frame. The integral is
  limited to half the shortening limit (in time) and stops while the lines are at a limit.
- A large error is pulled in the quicker way round (lengthening and shortening move the phase at different speeds
  when the rate term is not 0).
- Self-check: pulling in for 5 s without the error shrinking by 30 % logs once what was seen (lines at their limit,
  how much of what the writes asked the vblank intervals really moved, the display's frame measured at the mode's
  length, Fh against nominal, N, rate term, integral), then lets go and tries again 30 s later.
- On / off at run time: the menu's SIGNAL > Refresh Sync (shown only with `AA_VSYNC_LOCK_MENU=1` since 2026-11-28, see
  below, and when the board has the hook and `/dev/mem` opened), or `AA_VSYNC_LOCK` for one run (wins over the menu). Released before every mode change and set up for the new mode.

Model (`app/tests/vlock_sim.c`: camera field 16 682.3 us, references with 0.3 ms Gaussian jitter and 0.5 % of them
2 ms late, writes land in the frame being scanned out, 60 s; pull-in = when the true error last left 0.5 ms; the rest
over the last 30 s, true error without jitter):

| Mode, display mode | pull-in | mean / p99 error | lines | writes/s | old loop |
|---|---|---|---|---|---|
| 720p59.94 flip (display slower) | 1.5 s | 0.06 / 0.18 ms | -1..+1 | 11 | 2.7 s, 0.10 / 0.29 |
| 720p59.94 lowest delay | 0.7 s | 0.08 / 0.23 | -2..+1 | 9 | 2.8 s, 0.10 / 0.36 |
| 1080p60 flip (display faster, +1.1 lines a frame) | 0.9 s | 0.07 / 0.21 | -1..+3 | 15 | 2.8 s, 0.09 / 0.25 |
| 1080p60 lowest delay | 2.1 s | 0.05 / 0.18 | -1..+3 | 13 | |
| 1080p120 flip, every second vblank | 0.4 s | 0.08 / 0.25 | -4..+4 | 27 | never: +3 lines for good |
| 1080p120 lowest delay | refused | | | | |
| 1440p59.951 flip (display faster, +0.18 lines) | 2.5 s | 0.07 / 0.23 | -3..+3 | 17 | 4.4 s, 0.09 / 0.26 |
| 1440p59.951 lowest delay | 1.3 s | 0.07 / 0.25 | -2..+3 | 17 | |
| 1080p50 flip, PAL camera | 1.0 s | 0.06 / 0.24 | -2..+2 | 10 | |
| 1440p59.951 flip, the old loop's estimate started at 16.25 ms | | | | | never: +1.85 ms constant |
| 1440p59.951 flip, writes ignored / lengthening ignored | self-check: logged, released, retried | | | | |

**Choosing the mode** (`app/modepick.c`; `make apptest` checks it against the monitor's, the stick's, a 4K TV's and a
1366x768 TV's lists). Only what the kernel lists (it has already dropped what the link or the display controller
cannot carry), progressive, at most 594 MHz (`AA_MAX_PIXCLK_KHZ`), 4096 x 2304, 47 Hz or more. Automatic: the
screen's preferred size (if not above 2560x1600, `AA_AUTO_MAX`: measured below) if it has a mode within 0.2 % of the camera's rate there (59.94 / 60 for NTSC, 50 for PAL),
else 1920x1080, else 1280x720, else the largest size that has one, else (PAL) the same for 59.94 / 60, else (flip) a
multiple, else the preferred mode; at that size the rate nearest the camera's (59.94 before 60.00; measured while a
picture is locked). The monitor gets 2560x1440 at 59.951, PAL 1920x1080 at 50; the stick 1920x1080 at 59.94. `-W -H
-R` (now `-R 59.94` works) hold a size and / or rate for the run over the menu's stored mode; `AA_MODE_BY_STD=0` keeps
the screen's own rate. Following the standard (59.94 <-> 50) only with the rate automatic, and now also the size
(1440p59.951 -> 1080p50 for PAL on the monitor). The menu's SIGNAL > Resolution / Refresh rate (ui/ by its own
agent) get the list: 1280x720, 1920x1080, 2560x1440, 3840x2160 and the preferred size, one per rate (within 20 mHz
one), largest first. A mode change at run time re-makes the primary buffer, the menu buffers and their scaling, the
picture's place, the lock; the engine runs on (the picture stops for the modeset itself). The menu's hint line says
what the settings do together (tears with lowest delay at a rate not the camera's, judder in flip mode at a rate that
is neither the camera's nor a multiple, Refresh Sync's own reason) instead of refusing anything.

**The menu at bigger screens.** The menu is drawn into ordinary memory and copied into the visible buffer; both grow
with the pixels (x86 proxy, channel panel: 0.64 ms at 720p, 1.4 at 1080p, 2.5 at 1440p, 6.7 at 2160p; 3.7 / 8.3 /
14.7 / 33 MB to copy; the box was 11 ms at 720p, so ~40 ms at 1440p, estimated). The menu buffer is now at most
1920x1080 (`AA_MENU_MAX`), the screen's shape kept, scaled up by the menu plane (VOP2's Smart / Esmart windows scale;
a plane that refuses gets a screen-sized buffer, logged). The scan-out also costs memory bandwidth: a 1440p menu plane
at 60 Hz reads 885 MB/s, capped 500 MB/s; the black primary plane, still screen-sized, reads another 885 MB/s at
1440p, 2 GB/s at 2160p (estimated; not measured against the workers). A small scaled primary would remove that:
proposed, not built.

**Hot-plug.** At start the screen's identity read straight over DDC (board hook `sink_id`: EDID bytes 8..17 from the
connector's DDC bus, i2c-6 here) is compared with the EDID the kernel has; while running, the kernel's hot-plug uevents
(netlink) and the same DDC check every 3 s (`AA_DDC_POLL_S`, 0 = off; idle class) trigger a forced probe, and a
different screen gets its mode, planes and lock anew. When the DDC answer differs from the kernel's EDID twice in a
row (or a hot-plug event brings the same EDID on a board without the DDC hook, or a listed mode will not set), the
board's `redetect` hook writes `off` then `detect` to the connector's sysfs status; once per screen. A screen that
comes after start brings the picture up then (it ran headless before). Kernel behaviour assumed (no source here):
mainline dw-hdmi reads the EDID on every forced probe while connected, so the stale EDID means this BSP kernel keeps
it until it sees the connector disconnected (an HPD low it missed); a forced probe from DRM alone cannot refresh it.
The forced probe also needs DRM master (since Linux 5.x, others get the cached state): the receiver now logs when it
is not master.

**On the box (2026-11-28, camera on, the monitor above; measured).**

- Automatic choice: 2560x1440 at 59.951 Hz; video plane 720x576 -> 1920x1440 at (320, 0); the menu plane (Smart0)
  took a 1920x1080 buffer scaled to 2560x1440 and to 3840x2160. VOP2 frame register 0x05C90005 at 1440p, 0x04650005
  at 1080p (as predicted), the driver's 0x02EE0005 back after every run.
- Every one of the menu's 15 modes (2160p 50 / 59.94 / 60, 1440p 59.951 / 120 / 144, 1080p 50 / 59.94 / 60 / 100 /
  119.88 / 120, 720p 50 / 59.94 / 60) set at run time in 110 .. 370 ms with the receiver running; back to the
  automatic mode after it; `-W 1280 -H 720` kept over a stored mode.
- **3840x2160: every commit lands a refresh late** (1149 of 1150 in 17 s; 0 dropped, 0 repeated: a steady picture a
  refresh, 16.7 ms, later than at 1440p and below, where none is late). Not bandwidth: the same with the primary plane
  off (`AA_PRIMARY_OFF=1`), without the menu plane, with a 2 ms commit lead. So the automatic choice takes no size
  above 2560x1600 (`AA_AUTO_MAX`; a 4K screen gets 1080p); the menu and `-W -H` still offer 2160p.
- Cost (60 s per run, flip, lock off): tracker 78.6 % of core 0 at both 720p and 1440p (82 % at 2160p), the three
  workers 59 .. 64 %, 0 dropped blocks after start-up in every mode; an uncapped 2560x1440 menu buffer: tracker 83 %
  and 21 blocks dropped at start (the cap stays). The DDC watch: 0.5 % of a core, no difference in drops with it off.
  Channel panel redraw 25 .. 41 ms of CPU at the capped 1920x1080, 12 .. 16 ms at 720p (idle class).
- Display lock (60 s each, `AA_VSYNC_LOCK=1`, flip unless noted): in step at 720p59.94, 1080p59.94, 1080p60,
  1080p120 (every second refresh, 0 dropped in 3693), 1440p59.951, 1440p lowest delay, 720p lowest delay; refused at
  1080p120 lowest delay; error at exit within +-0.15 ms; 0 .. 2 dropped fields a minute. The old build at 1440p was in
  step this time (camera field 16 682 us): its failure depends on the start (the estimate's fixed point), so this
  neither confirms nor refutes the diagnosis above. Found and fixed on the box: right after the picture locked, the new
  period estimate briefly took a window across the snow-to-picture jump and the lock logged a refusal for a second
  (now such windows are not taken, and that refusal needs 2 s).
- Also found and fixed: the receiver crashed at start (the mode choice asked the engine for its status before the
  engine ran); the HDMI sound stopped for good at the first mode change (the kernel stops the stream, EBADFD; now
  prepared again).
- Mode changes cost the receiver dropped blocks: a modeset that changes the pixel clock much keeps its caller busy in
  the kernel, and the display thread is on core 0 above the tracker: 150 .. 360 blocks per change. The modeset now
  runs from cores 1-2 at normal priority (`AA_MODESET_CPUS`, "0" = as before): a rate change 0 blocks, a resolution
  change still 40 .. 80 (17 .. 30 ms; not the buffers: the primary and menu buffers are now kept for smaller modes,
  which changed nothing there), while the screen is resyncing to the new mode anyway. Menu open / close, the forced
  probe and the DDC watch: 0.
- Menu (keys through the hook): Resolution and Refresh rate apply, the confirm box keeps or reverts after 10 s, Refresh
  Sync switches the lock on and off at run time; the hint line shows the lock's reason.
- **By eye on the monitor (the owner, 2026-11-28):** the menu sharp enough at 1440p, resolution changes fine; Refresh
  Sync "adds some flicker to the view, and the flicker has the UI's part like glitching". The monitor has variable
  refresh, which may react to the frame length moving line by line; not looked into. So Refresh Sync is experimental:
  off by default and out of the menu (`AA_VSYNC_LOCK_MENU=1` shows the row again, `AA_VSYNC_LOCK=1` turns it on for a
  run). (2026-12-05: on by default and in the menu again; next section.) All the lock's numbers in this document are inside-the-box measurements (time stamps and vblank times), not
  what a screen shows.

## Refresh Sync on by default, and its margin (2026-12-05, DMA wide and the standard path, 1080p59.94)

Box, 5740 MHz, transmitter on (~30 dB C/N), 1920x1080 at 59.940 Hz (2200 x 1125, plane 720x576 -> 1440x1080), flip
mode, STEADY field display, `AA_LATDBG=1`; **measured** (time stamps and vblank times inside the box). Reports: the
session logs `boxtest/morning1` (before) and `lat/bt/s1` .. `s3` (after).

**The cause.** In the morning's run (build a3dcb6f) a field waited p50 15.6 ms (p1 13.5, max 16.8) from ready to the
vblank that showed it: nearly a whole refresh. Refresh Sync (the lock, `app/vlock.c`) was off: hidden and off by
default since 2026-11-28 (one VRR monitor flickered, above), and the owner's settings file says `vsync_lock 0`. A
59.94 Hz camera against a 59.940 Hz display beats very slowly, so the phase sits wherever it started for minutes; this
morning, at the worst place (the field complete just after a commit deadline).

**The change.** Refresh Sync is on by default and back in the menu (SIGNAL > Display > Refresh Sync; settings file
version 7 turns a version-6 `vsync_lock 0` on once; `AA_VSYNC_LOCK_MENU=0` hides it and keeps it off, as before).
The lock puts the vblank a margin after the field is complete. With the fixed 1.8 ms flip margin DMA wide dropped
1.1 % of its fields (its fields come irregularly: lateness against the 15 around it, p99.9 3.3-3.6 ms, against 1.4 ms
on the standard path), so the margin now follows the fields' own lateness over the last minute: flip the 99.9th
percentile + 0.25 ms (1 .. 6 ms), lowest delay the 99th + 0.25 ms (0.6 .. 3 ms); `AA_VSYNC_ADAPT=0` or a given
`AA_VSYNC_MARGIN_US` / `AA_VSYNC_FLIP_MARGIN_US` keeps the fixed margins.

| Stage (p50 unless said) | before (lock off) | lock, fixed margin (s1) | lock, margin follows (s3) |
|---|---|---|---|
| DMA wide: field ready -> its vblank | 15.6 ms (max 16.8) | 2.5 ms | 4.4 ms (p99 5.6) |
| DMA wide: fields dropped | 0 % | 1.16 % | 0.21 % |
| DMA wide: model capture -> HDMI out, top / bottom row | 33.7 / 34.5 ms | 21.0 / 21.8 ms | 22.4 / 23.2 ms |
| standard: field ready -> its vblank | (phase-dependent, up to a refresh) | 2.5 ms | 2.35 ms (p99 2.8) |
| standard: fields dropped | - | 0.06 % | 0.03 % |
| DMA wide lowest delay: top row written -> scanned out | - | 1.3 ms, torn 0.8-2.2 % | 1.65 ms (row 259: 2.6), torn 0.4-0.8 % |
| field copy at the field's end (STEADY) | 0.62 ms | 0.61 ms | 0.61 ms |

Standard path, model capture -> HDMI out: 21.0 / 21.8 ms (s3; s1 21.4 / 22.1). The margins at the end of s3: DMA wide
flip 3.25 ms (lateness p99.9 3.0 ms), standard 1.70 ms (1.45 ms), DMA wide lowest delay 1.60 ms (p99 1.35 ms). So DMA
wide pays ~1.9 ms over the fixed margin for a fifth of its dropped fields; the standard path gains ~0.2 ms. The lock
is in step 0.1-2.3 s after the picture locks; |phase error| p50 0.04-0.06 ms. The other stages do not
change: read -> consumed p50 1.25 ms, a line's capture -> in the buffer p50 1.7 ms.

**Tried and left off:** writing a STEADY field's rows as they come (`AA_FLIP_ROWS=1`, byte-identical; fieldout.c
`fo_inc_*`): the field's end -> ready 0.62 -> 0.35 ms, but on DMA wide the tracking thread (~80 % of core 0) then hands
its lines out later (row 259 p50 1.48 -> 1.62 ms, p99 3.5 -> 5.0 ms) and fields were late more often; no net gain.

**Not measured: the screen.** All of this is inside the box. The frame length moves by up to 4 lines a refresh; one
VRR monitor flickered with that on 2026-11-28. A capture card or another monitor has to be checked by eye.

## Refresh Sync and the screen: the lock's styles (2026-12-05 evening)

The owner's ASUS VG27AQ5A (Adaptive-Sync, up to 210 Hz; behind an HDMI splitter / capture card whose EDID the box
reads) flickered over the whole screen, the box's menu included, with Refresh Sync on: after each display rate change
(120 / 119.88 / 60 / 59.94 / automatic), then now and then, also back on automatic. The capture card showed no shift
(the menu banner steady to 0.01 px), so the screen itself reacts to the frame-time changes.

**What the lock does to the HDMI signal.** Only the vertical total: VOP2 DSP_VTOTAL_VS_END with the immediate bit,
the frame being scanned out gets vtotal + d lines (front porch); pixel clock, htotal, active area and sync unchanged,
no modeset. The classic lock (style 0) recomputes d every refresh: in step (box, DMA wide, 1080p59.94, AA_LATDBG) the
frame length changes on 15-18 % of refreshes (~630-830 a minute), mostly by one line (14.8 us), several times a
minute by 2-4; pulling in it jumps 0 -> +4 lines in one refresh and turns +4 -> -1 -> -4 when it picks the other
way; with nothing to follow for 0.5 s it lets go at once (back to the mode's frame), and every channel change is a new
pull-in at +-4. A rate change in the menu is a modeset: released before, set up anew after, nothing kept that could
stay wrong.

**Styles** (`AA_VSYNC_STYLE`, vlock.c "the style"; for a test also at run time with the debug hook
`lockstyle S [PULL]`):

| style | in step | pulling in | channel change / loss | letting go |
|---|---|---|---|---|
| 0 classic | proportional-integral every refresh, +4 / -4 lines (1080p) | +-4, any step | released after 0.5 s, new pull-in | at once |
| 1 gentle (default) | the rate's own whole lines (at 1080p59.94: the mode's frame) while the error's mean is within -300 .. +150 us (`AA_VSYNC_BAND_US`); outside, one line more or less until back at -75 us | proportional, whole lines by a sigma-delta, the rate's own +-2 (`AA_VSYNC_PULLLINES`) | the rate kept 3 s (`AA_VSYNC_HOLD_MS`), then let go; a picture back within that is a pull-in from where it was | a line a refresh |
| 2 smooth | proportional-integral, sigma-delta, the rate's own +-1 (`AA_VSYNC_STEPLINES`) | as gentle | as gentle | as gentle |

All gentle / smooth lines change by at most 1 from one refresh to the next (`AA_VSYNC_SLEW`).

Model (`app/tests/vlock_sim.c`, "the screen's view": DMA wide's lateness, 90 s, 3 runs; changes = frames whose length
differs from the one before; step = the largest such; in step = frames within 0.5 ms of the wanted phase):

| 1080p59.94 flip | classic | gentle | smooth |
|---|---|---|---|
| steady: changes a minute | 940 | 43 | 1655 |
| steady: largest step / offset (lines) | 4 / 4 | 1 / 2 | 1 / 2 |
| steady: frames within 0.5 ms | 99.1 % | 98.0 % | 96.7 % |
| a channel change every 8 s: changes a minute | 780 | 142 | 1142 |
| ... largest step / offset (lines) | 8 / 4 | 1 / 3 | 1 / 3 |
| ... frames within 0.5 ms | 84.6 % | 67.2 % | 70.3 % |

Gentle's price: its vblank sits ~0.15 ms later on average (the error mostly -300 .. 0 us), and a pull-in after a
channel change takes about twice as long (+-2 lines instead of +-4: up to ~4.7 s from the worst phase at 1080p59.94,
~2.3 s on average; `AA_VSYNC_PULLLINES=4`: nearly as quick as classic, 80.7 against 85.8 % of frames within 0.5 ms in the model, still a line a refresh).

Box (2026-12-05 17:13-17:26, 1080p59.94 flip STEADY, DMA wide, `AA_LATDBG`, ~95 s each; the frame lengths from the
lock's own records, the kernel's vblank times agreeing to 0.3 line sd; session logs `dma16/rsflicker`):

| | classic | gentle | smooth |
|---|---|---|---|
| frame length changes a minute | 952 | 110 | 1602 |
| largest change from one refresh to the next / offset from the mode (lines) | 8 / 4 | 1 / 2 | 1 / 2 |
| field ready -> its vblank, p50 / p99 (in step + 2 s) | 5.04 / 6.65 ms | 5.31 / 6.48 ms | 5.15 / 5.68 ms |
| fields shown a refresh late | 7 of 5142 | 6 of 5458 | 3 of 5493 |
| capture card: menu banner shift, sd (300 frames) | 0.02 px | 0.01 px | 0.02 px |

With 4 channel blips (1.5 s away, back) and a 60 / 59.94 Hz change and back: classic 763 changes a minute, jumps up to
8 lines, released and pulled in again at every blip; gentle 159, one line at a time (a 3-line difference only across a
modeset), the rate held through blips up to 3 s. DMA wide's field times wander by 0.3-0.5 ms, so gentle corrects
1-3 times a second on the box (0.4 in the model). Whether the ASUS still flickers is for the owner's eyes.

## Further reductions: candidates (2026-11-27)

Where the remaining time goes, what could still come off it, and what was built to find out. Nothing here was run
on the box (another test had it): the inputs are the AA_LATDBG records of 2026-11-26 **with a camera** (runs `sf`,
`sl`, `sfl`, `sll`: flip / lowest delay, without / with the display lock, 59.94
Hz, 90 .. 180 s each; before the NEON build), offline replays on the PC, and the code. Labels: **measured** (box,
2026-11-26, with a picture), **replay** (a recording through the real engine threads on the PC: x86, or aarch64 under
qemu), **model** (the measured per-frame times of every frame re-timed with the change, by analysis scripts of the research notes),
**estimated**, **proposed**. The records, the analysis scripts and the box test scripts named below (`lat2_*`) are
kept with the project's research notes, not in this repository: the switches in the tables are all a re-run needs.

### In short

- With a picture, lowest delay with the lock is **4.0 ms** capture -> HDMI out on average (model over every row, in
  step; measured on the 7 sampled rows: median 4.11 ms, top row 3.69, bottom 4.45). Of it: **2.4 ms** pipeline
  (capture -> line in the picture buffer, measured median 2.41, p99 3.04), 1.3 ms lock margin, 0.37 ms because the
  scan runs 5 % slower than the camera (0 at the top row, 0.75 at the bottom).
- Ranked by what it buys: **3-line USB frames** (an existing host parameter, -0.6 .. -0.9 ms, model), **the NEON
  worker** (done, unmeasured on the box: -0.4 .. -0.75 ms if its time falls by a third, model), **wake-on-work**
  (prototype `AA_WAKE=1`: -0.3 ms pipeline, and the smaller jitter lets the lock margin go from 1300 to 900 us at the
  same tear share: -0.7 ms in all, model), **scan-rate match** (prototype `AA_SCAN_MATCH=1`: -0.3 ms at the same tear
  share, picture 5 % smaller: a trade-off). Together, if all hold on the box: **~1.7 .. 2.5 ms** (model). The floor of
  this design is about 1.2 .. 1.5 ms (estimated, below).
- Flip mode with the lock (tear-free) is **21.6 ms**; 15.4 ms of it is the field itself (its top row waits for its
  bottom row). The same pipeline items plus tighter flip margins give ~19.5 .. 20 ms; the floor is ~17.5 ms. A "late
  flip" (lock phase so that the field completes just before the commit deadline) is what the lock already does; it
  cannot reach ~17 ms with a 2 ms pipeline.
- Without the lock the phase between camera and display decides (0 .. 16.7 ms, for minutes at a time on the 59.94 Hz
  mode): **the lock is the only item that matters there** (-6 .. -15 ms); everything below is inside that spread.
- Honest scale: after the lock, every remaining item is below a millisecond. Glass to glass, the camera (exposure,
  readout: several ms) and the screen (1 .. 30 ms of its own processing) are larger than all of it together, and no
  pilot perceives 1 ms. The lowest-delay mode with the lock has no refresh granularity (rows are raced, not frames),
  so these gains are real, but they are polish; the 17 ms between flip and lowest delay, and the lock, are not.

### Milliseconds still on the table

**Lowest delay + display lock** (today 4.0 ms mean, with a picture)

| # | Stage | Today | Floor | What it takes | Risk to picture / stability | Effort | Status |
|---|---|---|---|---|---|---|---|
| 1 | Frame size: a line waits for its frame's end in the radio (2.5 line times on average), the worker works on 6 lines at a time (0.96 ms), the tracker on 6 lines (0.26 ms) | 0.16 + 0.96 + 0.26 ms (measured / estimated) | 3-line frames: 0.06 + ~0.5 + 0.13 | `AA_LSYNC_N=3` (the analog image's LSYNC word 3 takes 2 .. 6 lines: no new image); firmware F1 to make it robust | medium: twice the hand-overs and antenna probes (untested); core 3 +10 .. 15 % CPU (estimated); demodulator: 0.05 % of luma pixels differ by > 8 levels, noise unchanged (replay) | test only (E5), F1 later | **-0.6 .. -0.9 ms** (model) |
| 2 | Worker time | 0.96 ms median, p90 1.42 (measured, before NEON) | ~0.3 with NEON and 3-line frames | NEON (done, 44 % fewer instructions, replay) | none (bit-identical, replay) | measure on the box, E1 | -0.4 .. -0.75 ms (model, if time x 0.65) |
| 3 | Waiting for the tracker: worker done -> tracker takes the block | 0.48 ms median (measured; of it: tracker still busy with blocks that piled up during its nap 0.39 median, napping 0.07 mean, an earlier frame not yet demodulated 0.03 mean) | 0.03 (a wake) | `AA_WAKE=1` (prototype): futex wake of the tracker by the worker that completes its block, of a worker by the reader | low: same order of work; fewer sleeps (replay: -62 % context switches, -11 % CPU) | done | -0.3 ms median (model: 2.41 -> 2.1 ms; replay x86: read -> consumed 0.47 -> 0.16 ms) |
| 4 | Lock margin (top row scanned this long after written) | 1300 us; 0.58 % of fields have a row written after its scan-out (model, every row) | ~0.6 ms after 1 - 3 | `AA_VSYNC_MARGIN_US` (exists): 900 with `AA_WAKE=1`, 700 with NEON as well | a late row shows the field before for one refresh in a 6-line strip | E2 | -0.4 ms at the same tear share (model: 900 us -> 0.54 %) |
| 5 | Scan slower than the camera (720 lines in 16.0 ms against 240 rows in 15.25 ms) | +0.37 ms mean (0 top, 0.75 bottom) | 0 | `AA_SCAN_MATCH=1` (prototype): picture 914 x 686 so that it scans at the camera's pace; or a display mode with vtotal 787 (proposed, no smaller picture) | picture 5 % smaller (trade-off, opt-in); the custom mode: sink compatibility | done / proposed | -0.3 ms at the same tear share (model: needs ~100 us more margin) |
| 6 | Head of line: the third worker shares core 3 with the reader (real-time) and the USB interrupts; its frames finish later, and the tracker takes blocks in order | mean 0.03, p99 0.35 ms; 19 % of frames wait for an earlier one (measured) | 0 | reader + USB interrupt on core 0 (proposed), or the core-3 worker taking a frame only when cores 1 and 2 are busy | low | small | ~-0.03 mean, ~-0.1 of margin (estimated) |
| 7 | USB transfer | 0.2 assumed minimum + 0.10 median measured excess (p99 0.21) | ~0.2 (wire 6.6 kB >= 0.125 ms; EHCI interrupt at the next 125 us microframe: Linux's default threshold, already the lowest) | only smaller frames (1); `AA_LATDBG=2` now records the driver's own completion time to split wire from scheduling | - | done (instrumentation) | -0.08 with 3-line frames (estimated) |
| 8 | Reader, look-ahead | 0.04 ms; tracker look-ahead 15.5 us, 5-tap luma filter +-0.23 us, resampling 0.12 us, chroma uses the line before (no look-ahead) | - | - | - | - | noise |
| 9 | Deep CPU idle states | not entered by today's polling threads (estimated: cores are busy or nap < 1 ms) | 0 | `AA_PMQOS=1` (prototype): CPU latency request 0 us while running | none | done | 0 expected; E1 counts idle entries |

**Flip mode + display lock** (tear-free; today 21.6 ms mean: top row 21.06, bottom 21.82 median, measured)

| # | Stage | Today | Floor | What it takes | Risk | Effort | Status |
|---|---|---|---|---|---|---|---|
| 1 | The field: top visible row to the field's end | 15.38 ms | 15.38 | inherent to showing whole fields | - | - | - |
| 2 | Pipeline of the field's last line | 2.46 ms median (measured) | ~1.0 | rows 1 - 3 of the table above | as above | as above | -0.3 (wake) -0.4 .. -0.75 (NEON) -0.6 .. -0.9 (3 lines) |
| 3 | Flip margin (field complete this long before the commit) | 1800 us: 0 of 10 110 fields missed (model) | ~1.0 | `AA_VSYNC_FLIP_MARGIN_US` (exists) | each miss is a field shown a refresh late (repeat + drop: the "1-pixel jump") | E3 | 1400: -0.4 ms, misses ~0.15 % with today's jitter (model) |
| 4 | Commit lead (thread wakes, commits) | 700 us; hardware deadline 170 us (measured 2026-11-26) | ~0.25 | `AA_FLIP_LEAD_US` (exists); or commit the moment the field is complete when the lock is in step (proposed: the ioctl then waits for the vblank) | late commits = judder | E3 / small | -0.3 (lead 400) or -0.5 (commit on ready, same safety) |
| 5 | Field copy into the hidden buffer at the end of the field | 0.20 ms (measured) | 0 | write each row into the buffer being filled as it comes (as the lowest-delay mode does; replays show the rows are final when handed out) | low (bob needs the row below: whole-field copy then) | ~40 lines, proposed | -0.2 |
| 6 | Vblank to the first active line | 0.56 ms (25 lines of porch and sync) | 0.22 (a mode with a 5-line back porch) | custom HDMI timing (proposed) | sink compatibility | small | -0.33, flip mode only |

Floor of the tear-free mode: 15.4 + 0.56 + ~1 + ~0.5 = **~17.5 ms** (top row); realistic with the table: ~19.5 .. 20.

**No lock** (default today): flip mode 26.6 .. 29 ms mean (model / snow), 17 .. 37 ms; lowest delay 10.3 ms mean,
1.5 .. 19 ms with tears. With the 59.94 Hz mode against a 59.94 Hz camera the phase stays put for minutes: the run
`sl` (lowest delay, no lock) sat at 17.8 ms median with 32 % of the refreshes torn for its 90 s; `sf` (flip) at 32.3
ms. The rows above apply one for one (-0.3 .. -2 ms) but disappear in that spread: **turn the lock on** (-8 ms flip,
-6 .. -15 ms lowest delay, measured 2026-11-26).

### 1. Radio and USB

- A frame is 6 video lines, handed to USB at the trigger 2.2 us after the sync edge of the line after its last one
  (3.7 us after that line's last picture sample): nothing to gain in the moment. A line's last sample waits 2.5
  line times on average (0.16 ms; the earlier 0.19 was half the frame's span), 1 line time with 3-line frames, 0.5
  with 2.
- The radio's hand-over gap is 4.6 us median with a picture (measured: p90 4.8, p99 21, the main-loop pass once per
  field at field line 10 is the long one), so it ends 6.8 us after the sync edge: before the picture (9.0 us) but
  inside the colour burst (5.3 .. 7.8 us). With 3-line frames the burst of one line in three is cut instead of one in
  six (estimated; the burst phase is averaged over many lines).
- 3-line frames on the host side (replay: the recordings re-cut at the third line pause of every frame,
  by a script of the research notes; every frame had its 5 line pauses): lock statistics identical (hsync %, coasted lines, fields);
  0.04 .. 0.06 % of the visible luma pixels differ by more than 8 levels, spread evenly over the picture, mean |difference|
  0.13 .. 0.17 levels; field-to-field noise (|field - field two before|) the same to 0.1 %; demodulator CPU the same
  within 2 % (x86, rxfile, 5 runs). Not reproduced offline: the radio's longer gap at the new boundaries and the
  antenna decision per frame (twice as often).
- The two 8 KiB slots of mode 27 tolerate one frame time of USB delay before the radio has to break out of its
  capture loop (a gap somewhere in the picture): 376 us today, 188 us with 3-line frames, against a measured arrival
  excess of p99 0.21 ms, max 1.09 ms. **Firmware F1** (below) before 3-line frames are used for real.
- USB: the driver's sources are not on this PC (only the user-space client). What can be said: 6657 bytes a frame
  is never a multiple of 512 (65 + 32 n), so every transfer ends with a short packet and completes at once; the
  host controller is EHCI (`ehci_hcd:usb1`, ~8000 interrupts a second), whose interrupt comes at the next 125 us
  microframe at best (Linux's default threshold, the lowest): ~60 us on average of the measured 0.10 ms excess
  (estimated). `AA_LATDBG=2` records `struct arlink_sock_rec.rx_ns` (the driver's completion time) per frame
  (`AA_LAT_USB`), so E1 shows how much of the arrival is kernel -> reader.

### 2. Host hand-offs

- Order: workers take frames strictly in arrival order (one counter); the tracker must take them in order (it is
  one state machine over the sample stream). Head of line, from the records: 19 % of frames find an earlier one
  still in a worker, mean 0.03 ms, p99 0.35 ms (measured, `sll`, `sfl`): most likely frames of the third worker, which
  shares core 3 with the reader (real-time, 19 % of that core) and the USB soft interrupt (15 %).
- The bigger part of "worker done -> tracker takes it" (0.48 ms median with a picture) is the tracker still busy
  with blocks that came while it napped (0.39 median): with a picture it spends 0.26 ms on a block that comes every
  0.38 ms, so each 600 us nap leaves a backlog. Wake-on-work removes the nap and with it the backlog (model: 0.48 ->
  0.18 ms median).
- `AA_WAKE=1` (`engine/aa_engine.c`): an idle worker sleeps on a futex word that the reader bumps (and wakes one
  sleeper) after queueing a frame; the tracker sleeps on another that the worker completing the tracker's next block
  bumps. Wakes only when somebody sleeps (a counter / flag first), sequentially consistent on both sides, 2 ms
  timeouts (the loops still see the stop and do their housekeeping). The order of the work is unchanged.
- Offline evidence (replay harness `harness/replay.c`: the real engine threads, the radio link stubbed, the
  recording paced by its own stamps, looped): x86, ls12 / ls8 x 10 (26 000 frames per run), no drop, same fields;
  read -> consumed median 0.47 -> 0.16 ms, worker done -> tracker 0.31 -> 0.015 ms; voluntary context switches
  214 000 -> 82 000, CPU -11 %; no 2 ms timeout ever reached (max wait 0.3 ms: no lost wake). aarch64 under qemu, the
  three recordings in sequential mode: fields identical with and without.
- Picture: the live (threaded) path is not deterministic and never was. The reader plans frame k with the tracker's
  state as it is then (window centre, levels, sync zones), several frames behind; two runs of today's build give
  fields differing in 0.3 % of the luma bytes (replay). Run in strict sequence (the harness's `RP_SEQ=1`, as rxfile
  does) the output is deterministic; today's build differs from that in 1.9 % of luma / 5.8 % of chroma bytes,
  `AA_WAKE=1` on x86 (where the tracker keeps up within a frame) in none of the visible rows. On the box the tracker
  stays a few frames behind either way; wake-on-work makes the plan's view fresher, never staler.
- Priorities and cores as they are: reader core 3 FIFO 10, tracker core 0 FIFO 9, display thread core 0 FIFO 11,
  workers cores 1 / 2 / 3 at nice -20, USB interrupt on core 3 (the mode switch script), housekeeping threads on
  core 3, menu in the idle class on cores 1 - 3. One cpufreq policy for all four cores (one clock), held at
  performance by the mode switch script: no frequency gain. Deep idle (RK3568 `cpu-sleep`, ~0.1 ms exit, estimated
  from the usual device tree): not entered while cores nap < 1 ms; `AA_PMQOS=1` rules it out with wake-on-work.

### 3. Look-ahead in the demodulator

A 6-line frame is demodulated only when complete, and that is not a choice of the host: the radio sends it only
then, and the worker's phase vote (pass 3a) uses the whole frame before pass 3b can decide a single step. The
first line of a frame therefore waits 5 line times in the radio plus the whole worker; only smaller frames (row 1)
or a worker that publishes its output in chunks (passes 3b - 6 already run 12 stream lines at a time; the tracker
would consume partial blocks: an `ardsp` change needing the bit-identical proof, ~-0.2 ms, superseded by 3-line
frames: proposed only) shorten that. Everything else looks ahead by microseconds: the tracker 130 samples = 15.5 us
when locked (needs the next sync edge and the template window), the 5-tap luma filter 2 read steps (0.23 us),
resampling one step (0.12 us); chroma's two-line average and the comb use the line before. These buy the lock and
the picture's sharpness and cost 0.016 ms: keep them.

### 4. Display

- The 3.7 .. 4.1 ms of the lowest-delay locked mode = pipeline (2.0 snow / 2.4 with a picture) + lock margin 1.3 +
  scan slower than the camera (0 .. 0.75). The lock's phase error (median of 15) is p1 .. p99 -0.34 .. +0.37 ms on
  the snow, -0.24 .. +0.29 with a picture; it adds to the pipeline's jitter (p99 - p50 0.64 ms, p99.9 - p50 1.67 ms
  measured; with wake-on-work 0.45 / 1.60, with wake-on-work and a worker a third faster 0.33 / 0.54, model).
- Scaler: VOP2's Esmart windows scale up vertically by bilinear interpolation (mainline `rockchip_drm_vop2.c`,
  scale-up filter bilinear; the box's kernel source was not checked; there is no "nearest" or integer mode through
  DRM). With a factor 239/719 an output line needs the plane row below it: row r is first read for output line
  3r-2 (top of the picture) .. 3r-1 (bottom), 3.5 .. 2.5 lines (78 .. 56 us) before the middle of "its" three lines,
  which the figures above call its scan-out. The tear model includes that allowance; the window's line
  buffer may read a little further ahead (unknown, estimated under one plane row, 67 us). 1:3 integer scaling would
  change nothing here: the interpolation is the same at 3.0.
- Tears against margin (model, every row of every block, `sll`, in step; a field counts as torn when any row is
  written after the scaler needs it):

  | lock margin | 1300 | 1100 | 1000 | 900 | 800 | 700 | 600 |
  |---|---|---|---|---|---|---|---|
  | today: fields torn / mean capture -> out | 0.58 % / 3.98 ms | 0.79 % / 3.78 | 1.00 % / 3.68 | 1.35 % / 3.58 | 2.5 % / 3.48 | 6.1 % / 3.38 | 15 % / 3.28 |
  | `AA_WAKE=1` | 0.46 % / 3.67 | 0.47 % / 3.47 | 0.50 % / 3.37 | **0.54 % / 3.27** | 0.68 % / 3.17 | 1.15 % / 3.07 | 2.9 % / 2.97 |
  | `AA_WAKE=1`, worker x 0.65 (NEON, guess) | 0.43 % / 3.13 | 0.44 % / 2.93 | 0.45 % / 2.83 | 0.49 % / 2.73 | 0.51 % / 2.63 | **0.60 % / 2.53** | 0.90 % / 2.43 |
  | `AA_WAKE=1` + `AA_SCAN_MATCH=1` | 0.45 % / 3.29 | 0.49 % / 3.09 | **0.57 % / 2.99** | 0.73 % / 2.89 | 2.0 % / 2.79 | 6.3 % / 2.69 | 18 % / 2.59 |

  (About 0.4 % of fields tear at any margin: blocks delayed by a millisecond or more - worker outliers, USB - that
  no margin short of 2 ms covers. 139 fields of 10 111 where the field timing itself was disturbed are left out.)
  Recommended once E1 / E2 confirm it on the box: margin **900 us with `AA_WAKE=1`**, 700 us if NEON gives a third.
  The margin is already a tunable (`AA_VSYNC_MARGIN_US`).
- Flip mode with the lock is already the "late flip": the lock puts the field's completion 1.8 ms + the 0.7 ms
  commit lead before the vblank. Per line: top row = 15.38 (rest of the field) + 2.46 (pipeline) + 0.08 (field
  callback one line later) + 0.20 (copy) + 1.8 + 0.7 + 0.56 (vblank -> first active line) = 21.2 ms; bottom row +0.7
  (measured 21.06 / 21.82 median). Against the lowest-delay mode's ~4 ms, tear-free costs 17 ms; the best tear-free
  figure reachable here is ~19.5 .. 20 ms (table above).
- Margins in flip mode (model, `sfl`, 10 110 fields in step, field complete -> commit deadline): misses at flip
  margin 1800 / 1500 / 1200 / 1000 us: 0 / 0.12 / 0.22 / 0.32 %. The lock's own phase noise dominates there, so
  wake-on-work does not narrow it in this model; E3 measures it.
- `AA_SCAN_MATCH=1` (`app/drmout.c`): in the 4:3 placement the picture is 686 lines high (240 rows x 63.56 us /
  22.24 us; PAL 286 x 64 / 26.67: also 686) and 914 wide, centred; the lock's phase target counts the picture's top
  line (`drmout_t.dst_y`: 0 at 720p otherwise, so no change there; on a screen narrower than 4:3 it is not 0, and the
  lock now aims at the picture's real top there: a small fix). In flip mode it gains nothing (the top row goes out
  0.38 ms later, the bottom one 0.37 earlier).
- Menu plane, atomic commits, copy: the menu plane is composed by the display controller at scan time (no delay;
  its 221 MB/s of memory reads are ~2 % of the bus, estimated: no measurable effect on the workers expected). An
  atomic non-blocking commit latches at the same vblank as the legacy SETPLANE (the 170 us deadline is the driver's
  and the hardware's): no gain, only a thread that need not block.

### 5. Outside our code

- **Screen**: monitors and TVs add their own processing: a gaming monitor at its native resolution ~1 .. 5 ms, a TV
  outside its game mode or any screen that scales 720p to its panel one or more frames (16 .. 50 ms, estimated from
  common figures). This is likely the largest single number in the chain: use the game / low-latency mode, ideally
  a panel whose native mode is 1280 x 720, or let the box send the panel's native mode (then the scaler is ours, free).
- **Capture stick** (the MACROSILICON one on the bench): USB video, compressed and buffered, tens of ms: useless for
  latency, fine for looking at the picture. Our own figures (AA_LATDBG) end at the HDMI port.
- **Camera**: an analog FPV camera reads its sensor line by line in step with the output; a row's light is on
  average half an exposure time plus the readout position old when it leaves the camera (a few ms; up to a field
  with a long exposure in the dark). Cameras with digital processing (WDR, some "starlight" models) can hold a whole
  field (+16.7 ms).
- **LED test** (phone at 240 fps, 4.2 ms per picture): shows the camera + receiver + screen together, the 17 ms
  between flip and lowest delay, and the lock's effect; it cannot resolve the sub-millisecond items here without
  hundreds of blinks. Put the LED at the same place in the picture in every setting (top and bottom differ by up to
  16 ms in camera and screen). For a millisecond: an LED in front of the camera and a photodiode on the screen into
  an oscilloscope.

### 6. Prototypes (all off by default; the defaults are today's behaviour)

| Switch | Where | What | Offline evidence | On-box test |
|---|---|---|---|---|
| `AA_WAKE=1` | `engine/aa_engine.c` | wake-on-work for workers and tracker (futexes) | replay x86: read -> consumed 0.47 -> 0.16 ms median, no drop, no lost wake, -62 % context switches; qemu aarch64: same fields | `lat2_e1_wake.sh` (base / wake / wake + PM QoS, 3 rounds), `lat2_e2_margin.sh` |
| `AA_PMQOS=1` | `engine/aa_engine.c` | `/dev/cpu_dma_latency` = 0 while the engine runs | builds; nothing to replay | in E1 (cpuidle entries counted per run) |
| `AA_LATDBG=2` | `engine/aa_engine.c`, `aa_latdbg.h` | per-frame record `AA_LAT_USB` (driver completion time, read return, stamps) | builds | E1 base runs |
| `AA_SCAN_MATCH=1` | `app/drmout.c`, `app/main.c` | 914 x 686 picture scanned at the camera's pace; lock target counts the picture's top | model: -0.3 ms at equal tears | `lat2_e4_scanmatch.sh` |
| `AA_LSYNC_N=3` (existed) | `engine/aa_engine.c` | 3-line USB frames | replay of re-cut recordings: 0.05 % of pixels > 8 levels, noise and lock unchanged; CPU same | `lat2_e5_n3.sh` (after NEON and after the lead's go: it changes what the radio does) |
| `AA_VSYNC_MARGIN_US`, `AA_VSYNC_FLIP_MARGIN_US`, `AA_FLIP_LEAD_US` (existed) | `app/main.c` | the lock's phase targets, the commit lead | model tables above | E2, `lat2_e3_flip.sh` |

To re-run one of these: build the receiver (`make`; `make tools` for the PC replays), start it with the switch
from the table in its environment and `AA_LATDBG=1`, and compare the percentiles `AA_LATDBG` prints at exit
(`engine/aa_latdbg.h`). The test scripts named in the last column belong to the research notes and are not in
this repository.

### 7. Firmware proposals (not built, not loaded)

- **F1, for 3-line frames.** (a) Four 4 KiB slots in mode 27 when the line timing asks for 3 lines or fewer (the
  ring of mode 21, `aa_small`, already exists: 3 video lines are ~105 stream lines, 3425 bytes with header and end
  mark): the radio then rides out 3 frame times (564 us) of USB delay instead of 188 us, if the USB send queue takes three
  frames in flight (mode 21 ran so; `ar_usb_tx_room()` decides). In `aa_stream_burst()`:
  `const int small = aa_small || (aa_sync && aa_ls_n <= 3);` for the slot choice and `nlmax`. (b) The antenna probe
  every 6 video lines, not every frame: a video-line counter kept across frames (`static unsigned aa_vl_tot;
  ++aa_vl_tot` where `vl` counts) and `aa_vl_tot % 6 == 1` instead of `vl == 1` as the probe condition; the switch at
  the next frame start as now. Diversity then behaves as today. (c) Optional: move the header fill and checksum
  (`f[0..17]`, `h[0..45]`) out of the hand-over gap: write the constant parts of every slot once at stream start,
  only seq / nl / stamps / chain at the gap; target a gap of ~3 us (from 4.6) so it ends before the burst (5.3 us
  after the edge). Expected: host -0.6 .. -0.9 ms (model), no picture loss if the gaps stay in the blanking.
- **F2, 2-line frames** (the parameter allows it): -0.2 ms more than 3 lines (radio 0.5 line times, worker a third;
  estimated), at 7866 frames a second: core 3 cannot carry the reader and the USB interrupts for that (estimated
  +30 % of a core); only with F1 and the reader moved off core 3.
- Not worth it: ending a frame earlier in the line (3.7 us), anything on the USB side of the radio (the transfer
  overlaps the next frame's capture already).

### 8. Not done, proposed

- Commit on ready in flip mode with the lock (row 4 of the flip table): ~25 lines in the display thread, -0.5 ms.
- Rows into the hidden buffer as they come in flip mode (row 5): ~40 lines, -0.2 ms.
- Reader and USB interrupt to core 0 (head of line, row 6 of the first table): two lines and the mode switch script's
  mask; the tracker then shares its core with a real-time thread of higher priority: measure before.
- Custom HDMI timing with vtotal 787 at 77.9 MHz (59.94 Hz, the scan at the camera's pace without shrinking the
  picture) or with a 5-line back porch (flip mode -0.33 ms): only on screens that take non-CEA timings.
- A worker that publishes chunks to the tracker (section 3): superseded by 3-line frames.

## Summary of the study (before the changes)

| | Tear-free flip mode (default) | Lowest-delay mode (lines into the visible buffer) |
|---|---|---|
| Measured tonight (snow: 60.054 Hz fields) | mean **34.2 ms**, 17.5 .. 68 ms; **46 % of fields never shown** | mean **10.4 ms**, 1.4 .. 22 ms; a tear inside the picture in 6.4 % of refreshes |
| Expected with an NTSC camera (59.94 Hz), as the code is (model) | mean **~26.6 ms** (18.4 .. 35 ms), ~2 % of fields dropped and ~2 % repeated, in bursts every 16.7 s | mean **~10.4 ms** (1.5 .. 19 ms), same tear share |
| Best possible on a free-running 60 Hz display (model) | mean ~26.6 ms (the NTSC case above is already there, apart from the drop / repeat bursts) | mean 10.4 ms |
| Best possible with the display held in step with the camera (model) | **~19.8 .. 20.5 ms**, constant | **~3.3 .. 4.0 ms**, constant, tear-free |

- The receiver's own work, capture of a line to that line in the picture buffer, is **2.0 ms** (median, measured;
  99 % within 2.9 ms). Everything else is waiting for the display: up to a field for the field to complete (flip
  mode), and on average half a refresh for the next vblank or for the scan to reach the line (both modes).
- So the big lever is not computation but **display timing**: hold the HDMI refresh in step with the camera (the VOP2
  frame length can be nudged a line at a time, measured below; fpvOS's kestrel-gnd does this as "Refresh Sync"), and
  write lines into the scanned-out buffer just ahead of the scan. That gives ~3.6 ms instead of ~26.6 ms, tear-free.
- Two defects found on the way, both cheap to fix: the flip thread loses half of all fields when the source is
  faster than 60 Hz (the snow is; so is any 262-line progressive source), and the lowest-delay mode writes no colour
  (it shows grey, or the colour of the last field of flip mode, frozen).
- **GPU** (Mesa panfrost, OpenGL ES 3.1 with compute, usable headless next to our display): a hand-over costs about
  as much CPU as the work it would take over, and 0.2 .. 5 ms of delay per round trip; the display path is already
  free on the display controller. Not worth it. **NEON** on the CPU is the better route to free CPU: the hot loops are
  not vectorised by the compiler today.
- **NPU**: the kernel driver is loaded, the runtime (librknnrt) is not on the box, and nothing in this pipeline maps
  onto a neural network without losing exactness and adding a frame of delay. No.

## 1. Latency budget, stage by stage

Measured with the instrumentation described at the end (`AA_LATDBG=1`), 180 s in flip mode and 90 s in the
lowest-delay mode, no signal, 2026-11-26. Percentiles over all frames / lines / fields of the run.

### (a) Radio: capture to USB hand-over, transfer

| | Value | How |
|---|---|---|
| A USB frame holds | 203 .. 207 stream lines of 15 reads = 6 video lines | measured |
| Capture span of a frame (first to last stamp) | 376.5 us median (351 .. 382) | measured (radio stamps) |
| Gap between frames (capture pause at hand-over) | 4.7 us median, p99 21 us | measured (radio stamps) |
| When a frame is sent | after its last line: a line's samples wait in the radio from 0 (frame's last line) to 0.38 ms (first line); a line's last sample waits **0.19 ms on average** | from the frame structure (estimated) |
| Arrival on the host minus the frame's end stamp, above its minimum | median 0.096 ms, p99 0.21 ms, max 1.09 ms | measured (drift-corrected: the radio clock runs 8 ppm slow against the host's) |
| The minimum itself (fastest transfer) | not measurable without a common clock; 6.6 kB at USB 2.0 high speed is at least 0.125 ms on the wire; **0.2 ms is assumed** in all capture-to-output numbers here | estimated |

### (b) - (d) Host pipeline: reader, workers, tracker

| Stage | median | p90 | p99 | max | How |
|---|---|---|---|---|---|
| (b) USB read returns -> frame planned and queued (reader thread) | 0.039 ms | 0.049 | 0.070 | 0.19 | measured |
| (c1) queued -> a worker starts it (workers poll every 100 us) | 0.075 ms | 0.155 | 0.251 | 1.95 | measured |
| (c2) worker demodulates the frame | 0.847 ms | 1.204 | 1.564 | 4.23 | measured |
| (d1) worker done -> tracking thread takes it (it naps 600 us when idle) | 0.368 ms | 0.672 | 1.18 | 2.85 | measured |
| (d2) tracking thread works through the block | 0.079 ms | 0.200 | 0.908 | 1.36 | measured |
| USB read -> block consumed | 1.57 ms | 2.06 | 2.51 | 4.81 | measured |
| **Capture of a line's last sample -> line in the picture buffer** | **1.99 ms** (mean 2.02) | 2.45 | 2.89 | 3.58 | measured, incl. the assumed 0.2 ms transfer |

(d) Look-ahead of the tracker. A locked line is handed out when `track()` runs, at sample
`track_at = next_sync + 0.03 L + (TL - TPRE) + 4` (`engine/ardsp.c`): it needs the sync edge of the next line and
the correlation template window after it (TPRE 5 us before, TL 18 us long). With 8.4 MS/s that is **130 samples =
15.5 us** past the end of the line: measured on the replay of `ls12.bin` (a real picture), 379 of 379 sampled lines
130 or 131 samples (replay). The snow path hands a line out 2 samples (0.2 us) after its end (measured). The chroma
two-line average uses the line before, not the line after: no look-ahead. 15.5 us is 4 % of a USB frame: on average
it adds 15.5 us (estimated); shortening it is not worth the work.

### (e) Field completion, field callback, field copy

| | Value | How |
|---|---|---|
| Field callback | when the line after the field's last line is emitted (locked: one line plus the look-ahead later, ~0.08 ms; snow: at once) | from the code |
| Field copy into the hidden buffer (on the tracking thread) | 0.20 ms median, max 0.43 ms | measured |
| Visible rows | field rows 20 .. 259; the field ends after row 261/262: the top visible row is captured 15.4 ms before the field is complete | from the code |

### (f) Flip request to the vblank at which the picture changes

| | Value | How |
|---|---|---|
| HDMI mode in use | 1280x720, 74.25 MHz, 1650 x 750: 60.0000 Hz, a line 22.22 us | measured |
| Refresh period | 16.6667 ms mean, p1 .. p99 16.656 .. 16.678 ms | measured (DRM vblank events) |
| Snow field rate | 60.054 Hz (262 lines of 63.556 us on the radio's clock): the field gains 15 us a refresh, a beat of 18.5 s | from the code, confirmed by 10 795 fields in 10 786 refreshes |
| Legacy SETPLANE | blocks until the vblank that latches it; returns 0.06 ms after it (p99 0.21) | measured |
| Commit deadline | a SETPLANE issued up to 16.5 ms after a vblank (0.17 ms before the next) still makes the next one; at 16.6 ms it waits a whole refresh more | measured (`disptest`, 12 tries per point) |
| Field ready -> SETPLANE latched, as logged | median 23.7 ms, max 33.2 ms: 90 % of fields wait for the flip thread, still blocked in the previous SETPLANE | measured |
| What is really on screen | **46 % of the refreshes repeat the field before, and 46 % of all fields are never shown** (a field that comes while the flip thread is blocked is copied into the very buffer being latched; the next one goes into the other buffer and is overwritten before it is shown) | measured (buffer contents tracked from the records) |
| The same code with an NTSC source (59.94 Hz) | ~1.8 % of fields dropped, ~1.9 % of refreshes repeated (in bursts each time the 16.7 s beat brings the field-ready time across the commit deadline); field ready -> on screen mean 8.4 ms | model (an event model of `main.c`'s flip code; it gives 49 % lost for the snow's 60.054 Hz, against 46 % measured) |
| PAL source (50 Hz) on the 60 Hz mode | one refresh in six repeats a field (judder); mean wait 7.9 ms | model |

### (g) What "latency" means per line

The display controller scales the 720 x 240 plane onto the full height of the 1280 x 720 mode: plane row r goes out
on display lines 3r .. 3r+2, so the scan moves down the picture at 66.7 us per row, while the camera delivers a row
every 63.56 us. Active video starts 25 lines (0.56 ms) after the vblank event (vsync 5 + back porch 20 lines,
assuming the VOP2 vblank interrupt is at frame start: estimated, +- 0.6 ms on all absolute numbers below).

- **Flip mode**: a whole field goes up at a vblank. The top row was captured about 15.4 ms before the field was
  complete, the bottom row just before; on screen the top row goes out first and the bottom row 15.9 ms later. So
  every row has nearly the same latency (bottom row +0.7 ms): rest of the field + pipeline + wait for the vblank +
  0.56 ms.
- **Lowest-delay mode**: each row is written 2.0 ms after its capture and goes out when the scan next reaches it.
  The wait is the phase between camera and display, nearly the same for every row of a field (+0.75 ms from top to
  bottom, because the scan is slower than the camera), and it sweeps through 0 .. 16.7 ms once per beat period
  (18.5 s for the snow, 16.7 s for an NTSC camera). Where the scan crosses the row being written there is a tear.

| Capture -> HDMI out, per line | top row | bottom row | all rows | How |
|---|---|---|---|---|
| Flip mode, snow | mean 33.8, 17.5 .. 67.6 ms | mean 34.6 | mean 34.2, p10 21.6, p50 33.7, p90 47.7 | measured |
| Lowest-delay mode, snow | mean 10.4, 1.4 .. 19.7 ms | mean 10.3 | mean 10.4, p10 3.6, p50 10.5, p90 17.0, max 22 | measured |
| Lowest-delay: scan of a row minus its write | uniform over -8.3 .. +8.3 ms (each eighth of a refresh holds 11.6 .. 12.8 % of the rows) | | | measured |
| Lowest-delay: refreshes with a tear inside the picture | 6.4 % (346 of 5384) | | | measured |

### Where the milliseconds are

Mean values. Flip mode with an NTSC camera is the model (the snow's 60.054 Hz exaggerates the flip problem); its
inputs are the measured pipeline and display numbers above.

| Stage | Flip mode (NTSC, model) | Lowest-delay mode | Flip, display in step (model) | Lowest-delay, display in step (model) |
|---|---|---|---|---|
| (a) radio: line end -> frame end | 0.19 (bottom row of the field) | 0.19 | 0.19 | 0.19 |
| (a) USB transfer (assumed minimum + measured excess) | 0.30 | 0.30 | 0.30 | 0.30 |
| (b) reader | 0.04 | 0.04 | 0.04 | 0.04 |
| (c) queue wait + worker | 1.02 | 1.02 | 1.02 | 1.02 |
| (d) wait for the tracking thread + about half of its work on the block | 0.47 | 0.47 | 0.47 | 0.47 |
| (d) look-ahead (locked) | 0.02 | 0.02 | 0.02 | 0.02 |
| = line in the picture buffer | **2.0** | **2.0** | **2.0** | **2.0** |
| rest of the field after the top visible row (flip only) | 15.4 | - | 15.4 | - |
| (e) field callback + copy | 0.3 | - | 0.3 | - |
| (f) wait for the vblank / for the scan to reach the row | 8.4 | 8.3 | ~1.5 (margin: the pipeline's p99.9 less its median, 1.25, + copy + commit deadline) | ~1.25 (the pipeline's p99.9, 3.25 ms, less its median) |
| (g) vblank -> first active line, row position | 0.6 .. 1.3 | 0 .. 0.75 | 0.6 .. 1.3 | 0 .. 0.75 |
| **Capture -> HDMI out** (top .. bottom row) | **~26.7 .. 27.4** | **~10.4** (1.5 .. 19) | **~19.8 .. 20.5** | **~3.3 .. 4.0** |

The theoretical minimum on a free-running 60 Hz display is the "wait" row at its mean of half a refresh (8.3 ms):
flip mode cannot go below ~26.6 ms on average, the lowest-delay mode not below ~10.4 ms. Held in step, the lowest-delay
mode's floor is the pipeline itself plus its jitter, ~3.3 ms; the flip mode's floor is a field plus ~4 ms.

### Cheap changes that remove delay (or stutter)

(1 - 4 are done: "After the changes" above.)

1. **Flip thread: commit at a deadline, never into a buffer that is waiting for a vblank** (`app/main.c`). Today a
   blocking SETPLANE per field plus "copy into the buffer that is not `front`" loses half the fields of any source
   faster than 60 Hz (measured: 46 %) and drops / repeats ~2 % of an NTSC camera's fields in bursts (model).
   Proposed: the flip thread wakes at a fixed time before each vblank (about 1 ms; the deadline is 0.17 ms) and
   commits the newest complete field; `on_field` always copies into the buffer that is neither on screen nor
   committed. Model: lost fields 49 % -> 0.9 % at 60.054 Hz, 1.8 % -> 0.7 % at 59.94 Hz, latency unchanged.
2. **Lowest-delay mode: write the chroma too** (`app/main.c` `on_line`). It writes only the luma rows: the picture is
   grey, or (after switching from flip mode at run time) shows the last flip-mode field's colour, frozen. A chroma
   row is complete with the even line of each pair: copy it there. No latency change; the mode becomes usable.
3. **HDMI mode by the source's standard**: the sink offers 1280x720 at 74.176 MHz (59.9402 Hz, measured 16.6833 ms a
   refresh after SETCRTC, which took 117 ms) and at 50 Hz (1980 x 750). For NTSC the beat then goes from 16.7 s to
   the camera crystal's error (minutes), for PAL the one-in-six repeated refresh goes away. `drmout_open` picks by
   width, height and the rounded refresh only (60 matches both 60 and 59.94): it needs to pick by clock. The sink
   here is a capture device (EDID name MACROSILICON); whether a given monitor takes it is to be seen.
4. **Hold the display in step with the camera** (the big one): VOP2's `DSP_VTOTAL_VS_END` (VP0 at `0xfe040c50`,
   holding 0x02ee0005 = vtotal 750, sync 5) with its immediate bit (bit 15), as kestrel-gnd's
   `hal/rockchip/vop2_frame_length.cpp` writes it through `/dev/mem`. Measured tonight with `disptest` (register
   restored afterwards): vtotal 751 = 16.6889 ms a refresh, 749 = 16.6444 ms, i.e. +-22.2 us per refresh per line.
   With the 59.94 Hz mode only the camera's crystal error has to be followed (a line now and then); on the 60 Hz mode
   about three refreshes in four need a line more. The tracker knows each field's timing to a fraction of a line, so
   the control loop needs no new measurement. Then the lowest-delay mode becomes tear-free at ~3.3 .. 4.0 ms and the
   flip mode a constant ~20 ms. Risk: displays that blank when the frame length changes (kestrel keeps it per screen and
   off by default for that reason).
5. **Wake the pipeline on work, not on timers**: the tracking thread naps 600 us and the workers poll every 100 us;
   together 0.44 ms of the 2.0 ms (medians, measured). A futex / eventfd wake would save most of it; the reason for
   the long nap was the CPU cost of short ones (14 % of the tracking core at 200 us, FINDINGS session 13): measure it.
   (2026-11-27: prototype `AA_WAKE=1`, see "Further reductions: candidates".)
6. Not worth it: shortening the look-ahead (15.5 us), smaller USB frames (0.19 ms mean in the radio, but every frame
   hand-over is a capture pause). (2026-11-27: smaller frames also halve the worker's and the tracker's time per
   block, together -0.6 .. -0.9 ms, model; the hand-overs stay in the blanking: see "Further reductions".)

## 2. CPU budget

Measured from `/proc` over 20 s inside one script on the box (no ssh traffic meanwhile), no signal. With
`AA_LATDBG=1` switched on the numbers are the same within 0.3 % of a core and no block was dropped, so the
instrumentation does not disturb what it measures.

| Thread (core) | % of a core | Notes |
|---|---|---|
| USB reader (3, real-time) | 19.4 | read, copy, plan |
| Worker 1 (1) / 2 (2) / 3 (3) | 81.2 / 81.5 / 72 .. 76 | FM demodulation, 0.85 ms per frame |
| Tracking thread (0, real-time) | 44.1 without signal; **~60 with a picture** (replay: correlation and levels 17 %, line output 43 %) | measured / replay; the code comment says ~75 % |
| Flip thread, menu, keys, gain, sweep, line timing | 1.4, 0.9, 0.9, 0.2, 0.5, 0.0 | |
| Cores 0 / 1 / 2 / 3 busy | 47.7 / 82.2 / 82.2 / 97.7 (14.6 % of core 3 is the USB soft interrupt) | about 3.1 of 4 cores |

A side observation: copying a 17 MB file to the box over its USB network while the receiver ran cost 366 dropped
blocks in 40 s (core 3 is full); ssh / scp traffic disturbs the receiver, so measurements must run inside one script.

### The worker's passes (`engine/frame_v3.inc`)

Profiler (`ARDSP_PROF=1`), ns per USB frame, live without signal / replay of `ls12.bin` with a picture:

| Pass | live | replay | share | Code lines | Kind of work |
|---|---|---|---|---|---|
| 1 phasor products, validity, angles | 170 | 155 | 18 % | 50 (+42 `v3_angles`) | products: regular; validity and receiver-recovery state machine: per-sample decisions; atan2: already NEON (4 at a time) |
| 2 coarse step angle | 49 | 45 | 5 % | 13 | regular |
| 3a phase vote | 34 | 32 | 4 % | 88 | histogram scatter, decisions |
| 3b per-step frequency (2-or-3 sample decision, candidates, holes) | 172 | 185 | 18 .. 21 % | 175 | data-dependent branches throughout |
| 4 tracking / video path filters | 132 | 115 | 13 .. 14 % | 21 | regular 3- and 5-tap filters with validity masks |
| 5 chroma products, box sums, gate | 175 | 170 | 18 .. 19 % | 75 | regular multiply-accumulate, one gate per cell |
| 6 resample onto the output grid | 219 | 188 | 21 .. 23 % | 32 | linear interpolation at irregular (monotonic) step times, 7-field stores |
| Total | 952 | 890 | | ~500 | |

About 60 % of the worker's time is regular array arithmetic (passes 2, 4, 5, 6 and the products of pass 1), about
40 % per-sample decisions (3a, 3b, the validity of pass 1). The tracking thread's work is mostly decisions: the
template correlation in `track()` is a regular multiply-accumulate (151 taps, 11 .. 33 lags a line), the line output
(`emit_line_body`, 360 lines) is per-pixel stand-in decisions, look-up tables, the colour cells and despeckle.

Is it vectorised? Disassembly of the build (`aarch64-linux-gnu-objdump`, counting instructions on vector registers):

| Function | instructions | vector | conditional branches |
|---|---|---|---|
| `ardsp_v3_work` (passes 1 .. 6 except 5's products) | 4967 | 173 (3.5 %, the inlined NEON `v3_angles`) | 480 |
| `v3_chroma_products` | 270 | 0 | 20 |
| `track` | 3075 | 56 (1.8 %) | 327 |
| `emit_line_body` | 2877 | 20 (0.7 %) | 248 |
| `freerun` (snow) | 813 | 189 (23 %) | 54 |

GCC (`-O3 -ffast-math -mcpu=cortex-a55`) does not vectorise the passes: their loops carry validity flags, ring
indices (`W_()`) and loop-carried state. Hand-written NEON for passes 4, 5 and 6 (and 2) is the realistic way to free
CPU: an estimated 2x on those loops is ~0.6 of a core (estimated), with no latency cost (it shortens the worker's
0.85 ms per frame instead).

### NEON in the worker (2026-11-26, night)

Done in `engine/frame_v3.inc` (passes 1, 3b, 4, 5's colour box, 6), with the rule that the picture must not change:
every NEON loop does per element the same float operations in the same order as the plain C is compiled to,
including the multiply-adds gcc fuses there. `-DARDSP_SCALAR` builds the plain C instead (as every non-ARM machine
does); on aarch64 the two builds give the same bits.

- **Pass 1**: a whole stream line at once when nothing in it is special (not recovering, no repeated sample, none below
  the off-time level): I/Q, balance, phasor products, amplitudes, weak flags, read phases, step times; otherwise the
  per-sample loop. (The angles were already NEON; their plain C now matches the NEON bits on aarch64 too.)
- **Pass 3b**: the 14 in-line steps of a line at once when all are valid, of one clock phase and in one sync zone,
  with the levels known; also the plan values the per-step loop read again after every byte store are locals now.
- **Pass 4**: four steps at a time (five-tap luma filter, the default `ARDSP_VSMOOTH=2`).
- **Pass 5**: the colour box and gate four evaluations at a time. The products (a phase recurrence and running sums)
  are left as they were.
- **Pass 6**: its own function (its cursors and running sum had lived on the stack), four output samples at a time
  including the step search, one load for the "next to a filled-in step" test.
- Left alone: pass 2 (coarse angle: the top-band fold depends on the step before), the vote (3a: histogram scatter),
  pass 3b's line-boundary steps and second look (decisions), pass 5's products; the tracker.

Two pitfalls found on the way: `-ffast-math` regroups chains of NEON multiplications or additions too (`vmulq_f32` is
a plain `*` to gcc; only the fused multiply-adds are left alone), so `V3_KEEP()` pins such intermediates; and gcc's
`vmlaq_f32` is not fused, while the same expression in plain C is.

**Correctness (replay, qemu-aarch64 and x86; `ls12`, `ls8`, `ls9`, the whole recordings):** the demodulator's output
stream (every `ardsp_smp_t` of every frame, compared byte for byte), all rendered colour fields, the lock log, the
line log (`ARDSP_HLOG`), the debug messages and the statistics are identical to the as-found build, for the NEON
build, the `-DARDSP_SCALAR` aarch64 build (each against the as-found aarch64 build) and the x86 build (against the
as-found x86 build). (For scale: the as-found x86 and aarch64 builds differ from each other in 6.7 of 8.3 million
samples, by up to 0.002 MHz, from fast-math and fused multiply-adds: 0.1 .. 0.3 % of the field bytes, by up to 21
levels.)

**Off the box: aarch64 instructions executed per frame** (qemu, every instruction of the worker counted; whole
recordings; as found -> now):

| Pass | `ls12` | `ls8` | `ls9` | change |
|---|---|---|---|---|
| 1 products, validity, angles | 238 k -> 79 k | 239 k -> 80 k | 238 k -> 79 k | -67 % |
| 2 coarse | 77 k -> 76 k | 77 k -> 77 k | 76 k -> 76 k | (left) |
| 3a vote | 45 k -> 45 k | 45 k -> 45 k | 44 k -> 44 k | (left) |
| 3b frequency | 280 k -> 114 k | 281 k -> 113 k | 279 k -> 114 k | -59 % |
| 4 smoothing | 166 k -> 67 k | 167 k -> 67 k | 166 k -> 67 k | -60 % |
| 5 chroma | 244 k -> 201 k | 245 k -> 201 k | 244 k -> 200 k | -18 % (box only) |
| 6 resample | 347 k -> 199 k | 349 k -> 200 k | 347 k -> 199 k | -43 % |
| worker total | 1397 k -> 781 k | 1403 k -> 783 k | 1395 k -> 779 k | **-44 %** |

(2600 frames each. The shares of the as-found build match the profiler's on the box within a few points, so the count
is a fair stand-in for the split; 1.4 M instructions in the measured 0.85 ms is ~0.8 per cycle.) Instructions are
not time on an in-order core (load-use and FP latencies, branch misses, memory), so the saving in time is an estimate
until measured: if time fell with the count, the three workers (2.35 cores) would need ~1.3; expect less.

**On the box** (2026-11-26 evening, with the camera, the NEON build against the one before): the three workers
went from 91 / 93 / 81 % to 59 / 59 / 66 % of a core, core 3 from 99.6 % to 90 % busy. The per-pass profile and
the replay timings on the box have not been measured yet.

### NEON in the tracker (2026-11-30)

The tracking thread (`engine/ardsp.c` outside the spliced worker, core 0, ~78-80 % of it with a picture) under the
same rule: the picture must not change, every NEON loop does per element what the box's build compiles the plain C
next to it to (fused multiply-adds, gcc's own 4-lane reduction of the correlation), `V3_KEEP()` against regrouping.
`-DARDSP_SCALAR` or `-DARDSP_TRK_SCALAR` (the workers' NEON, the tracker's plain C) builds the plain loops.

Profile before (aarch64 instructions, the tracker alone replayed from the demodulator's output of `ls12`, STANDARD
without the level table): 49.8 k a line. The luma pixel loop ~48 %, the colour speckle filter and the colour cells
~12 % and ~10 % (even rows only), the template correlation 8 %, the template-window sums (made on every line, used on a
few) 4 %, the search-window copy 3 %, the rest decisions. Without a signal: the snow lines 42 %, acquisition attempts
(one every 3.65 ms) 36 %, the boot statistics' cos / sin 17.5 %.

- Luma: 16 pixels at a time; the line's samples de-interleaved, each pixel's two by table look-up in a 16-sample
  window, the luma curve and the noise filter by table look-up (TBL / TBX).
- Colour cells (NTSC: STANDARD with and without the level table, LEGACY), four at a time; the speckle filter eight at a
  time in 16-bit integers with the same rounding.
- Correlation four lags at a time, each as gcc's loop; the search window's copy; the template-window sums only on the
  lines that use them. Snow lines and the acquisition fold in NEON. `getenv()` out of the per-line and per-attempt paths.

| aarch64 instructions (qemu; `ls12`, whole) | before | after | change |
|---|---|---|---|
| a line, STANDARD (default) | 49.8 k | 22.4 k | -55 % |
| a line, LEGACY | 52.0 k | 23.4 k | -55 % |
| a snow line (`noise1`, measured on the tree of 2026-11-30 morning) | 28.7 k | 13.9 k | -52 % |

Correctness: full pipeline (rxfile) on `ls12`, `ls8`, `ls9` and `noise1`, STANDARD with the defaults and LEGACY
(`ARDSP_PICMODE=2 ARDSP_OSDFIX=0 ARDSP_STDRESET=0`), x86 and qemu-aarch64, plus the aarch64 `-DARDSP_SCALAR` and
`-DARDSP_TRK_SCALAR` builds: all raw fields, the line log, the debug messages and the statistics byte-identical to the
tree without the change. Two candidate changes were dropped because the box's fast-math build then compiled a plain
loop differently (one colour cell one level off in a few fields): a resumed search in the level table, and a shortcut
in the vertical-interval test.

**Estimate, not measured:** in-order core, table look-ups of several cycles, the same memory traffic from the ring:
by the workers' ratio (-44 % instructions gave about -31 % CPU) the tracking stage should take 32 .. 43 % less time,
the tracking thread about 45 .. 58 % of core 0 with a picture (from ~79 %), about 30 % on the snow (from 44 %). To be
measured on the box: replay timing (`RX_TIMING`) and live per-thread CPU, old and new alternating (the A/B
scripts are kept with the session notes, outside the repository).

## 3. GPU

What the box has (measured, fpvOS 2026.10 on kernel 6.12.69):

- Driver: **panfrost** (Mesa), not ARM's blob: `panfrost fde60000.gpu: mali-g52 id 0x7402`, one shader core, DRM
  render node `/dev/dri/renderD130` (card2). No `/dev/mali*`, no `libmali`.
- User space: Mesa 25.2.7 (`libgallium-25.2.7.so`), `libEGL`, `libGLESv2`, `libgbm` (+ `dri_gbm.so`), `libdrm`. **No
  OpenCL** (no `libOpenCL`, no rusticl, no ICD), no Vulkan driver installed.
- Context: EGL 1.5, surfaceless platform and context, dma-buf import; **OpenGL ES 3.1, "Mali-G52 r1 (Panfrost)",
  GLSL ES 3.10: compute shaders work**, headless, on the render node, while the receiver holds the display (no DRM
  master needed). kestrel-gnd uses the same stack (GBM + EGL + GLES on the display card).
- GPU clock: devfreq 200 .. 800 MHz, `simple_ondemand`; it stayed at 200 MHz through the tests.

Measured with a standalone test (`gputest.c`, outside the repository), 2000 iterations each:

| Test | receiver stopped | receiver running | CPU time per call (stopped / running) |
|---|---|---|---|
| One USB frame's samples (4096 I/Q) up, compute pass (phase difference + atan2), result read back | median 0.18 ms, p99 0.38 .. 0.54 | median 1.29 ms, p90 2.9, p99 4.8 | 0.165 / 0.47 ms |
| The same pass on one A55 core, scalar `atan2f` | 0.36 ms | | 0.37 ms |
| The receiver's own pass 1 (products + validity + NEON atan2) for a frame | | 0.17 ms | |
| A field (720x240 luma + 360x120 CbCr) up with `glTexSubImage2D`, scaled to 960x720 with YCbCr -> RGB, finished | median 1.30 ms, p99 1.49 | median 3.3 ms, p99 7.7 | 0.43 / 0.96 ms |
| The field in a dma-buf (pitch 768) sampled in place, 960x720, finished | median 0.66 ms | | 0.25 ms (incl. the CPU's own write) |

Running the GPU test next to the receiver cost 2 dropped blocks in ~16 s.

Judgement:

- **Demodulator stages on the GPU**: the CPU cost of one hand-over (0.165 ms idle, 0.47 ms with the cores busy, as
  they always are) is as large as the whole of pass 1 on the CPU (0.17 ms with NEON). The large regular passes (4, 5,
  6: ~55 % of the worker) sit between pass 3b (decisions, CPU) and the tracking thread (CPU): two hand-overs per
  frame, ~0.33 .. 0.9 ms of CPU and 0.4 .. 2.6 ms of delay per frame, for ~0.5 ms of work. Batching 8 frames would
  divide the CPU cost by 8 and add 3 ms of delay (8 x 0.38 ms) plus the round trip. That saves little CPU and costs
  more delay than everything after the radio together. **No.**
- **Display path** (scaling, colour conversion, into scan-out): already done by the display controller at no CPU
  cost (NV12 plane scaled by the VOP); the CPU copy is 0.2 ms a field. A GPU pass would cost 0.25 .. 0.96 ms of CPU
  and 0.66 .. 3.3 ms of delay per field. **No.** The only use would be a picture filter that needs a whole field
  (sharpening, temporal denoise), in flip mode only, at the price of ~1 ms.
- **NEON on the CPU** gets the CPU saving without any delay (section 2).

## 4. NPU

- What it is: the RK3568's NPU (Rockchip RKNPU, about 1 TOPS int8; int8 / int16 / fp16) runs neural-network graphs
  converted offline with RKNN-Toolkit2 and executed by the closed runtime `librknnrt`: fixed tensors in, fixed tensors
  out, one inference at a time. It does not run arbitrary code.
- On the box (measured): the kernel driver is there (`[drm] Initialized rknpu 0.9.8`, `/dev/dri/card1` +
  `renderD129`, devfreq 200 .. 900 MHz, 600 MHz now; the probe also logs "can't request region" and "IRQ npu_irq not
  found", its interrupt then shows as `fde40000.npu` shared with its IOMMU). **No user-space runtime**: no
  `librknnrt`, no `rknn_server`, nothing that could load a model.
- Does anything map onto it?
  - FM demodulation: the decisions that make this demodulator work (2-or-3 native samples per read from the exact
    read phase, candidate choice between neighbours, holes and stalls) are exact rules, not a learned function. A
    small convolutional network could approximate them only after training on the current demodulator's own output,
    and int8 / int16 arithmetic loses the fraction-of-a-sample precision the sync edge and the luma need. It would
    be at best as good as what it imitates.
  - Denoising: a small CNN over a field (e.g. 3 layers on 720 x 240) is within the NPU's throughput, but it needs a
    whole field (or bands of it), so it adds at least a few ms in flip mode and cannot work line by line in the
    lowest-delay mode; and it changes the picture in ways that must be judged against a real one.
  - Delay: inference is per tensor; with 6-line frames the input would have to be batched, adding at least one frame
    (0.38 ms) plus the call (typically around a millisecond for small models on this NPU: estimated).
  - **Verdict: no.** Nothing to gain in delay, nothing exact enough for the demodulator, no runtime installed.

## 5. Recommendation

(1 - 4 of the table are done: "After the changes" above; the display lock is opt-in.)

Ranked by gain per effort and risk:

| # | Change | Gain | Effort | Risk |
|---|---|---|---|---|
| 1 | Deadline flip, no copy into a committed buffer | fields lost: 46 % -> ~1 % for >60 Hz sources, ~2 % -> <1 % for NTSC (model); delay unchanged | ~40 lines, `main.c` | low |
| 2 | Chroma in the lowest-delay mode | makes the 10 ms mode usable in colour | ~15 lines, `main.c` | low |
| 3 | HDMI mode by standard (59.94 / 50 Hz) | NTSC: the beat goes from 16.7 s to minutes; PAL: no repeated refreshes | ~30 lines, `drmout.c` | low (one blank at a standard change; per-monitor check) |
| 4 | Display held in step (VOP2 frame length, as kestrel's Refresh Sync), lowest-delay writes as the default | **~26.6 ms -> ~3.6 ms**, tear-free, no stutter | ~150 lines, new | medium (monitors that blank on frame-length changes; `/dev/mem`) |
| 5 | Event-driven wake of tracker and workers | ~0.4 ms | small | low-medium (CPU of the wake-ups: measure) |
| 6 | NEON for passes 2, 4, 5, 6 | ~0.6 core freed, ~0.2 ms | medium | low (replays must stay byte-identical, as `rxfile` checks allow) |
| - | GPU, NPU | none | | |

The first three I would do: **(1)** the deadline flip and **(2)** the lowest-delay chroma (both defects, both small),
then **(4)** the display lock with the 59.94 / 50 Hz mode (**3**) underneath it, because that is where almost all of
the remaining delay is.

### To confirm with a camera and a phone (LED test)

- A camera looking at an LED that blinks (a few Hz, sharp edges), the LED and the receiver's screen side by side in
  a 240 fps phone video: count frames between the LED and its image. 4.2 ms resolution per pair, so average 20 or
  more blinks; put the LED once at the top and once at the bottom of the camera's picture. Do it in both display
  modes, and on the screen that will be used (its own delay comes on top, as does the camera's: a CMOS camera's
  readout adds up to a field).
- Expected difference between the modes: ~16 ms (flip ~27 ms, lowest-delay ~10 ms, mean, plus camera and screen).
  The lowest-delay mode's delay should sweep 1.5 .. 19 ms over 16.7 s; with a display lock it should stay at ~3.6 ms.
- With a signal, also: the locked tracker's CPU live (replay says ~60 % of its core), dropped blocks in each mode,
  the field rate of the camera (262.5 or 262 lines: a 262-line camera runs at 60.05 Hz and hits the flip defect), and
  whether the monitor keeps its picture through the 59.94 Hz mode and through +-1-line frame length changes.

## How it was measured

- `AA_LATDBG=1` (off by default; `engine/aa_latdbg.h` documents the records): fixed-size records with
  CLOCK_MONOTONIC times, in one array allocated and touched at start (64 MB, `AA_LATDBG_MB`), written to
  `/tmp/aa-lat.bin` (`AA_LATDBG_FILE`) at exit with a few percentiles on stderr. Hooks: USB read return, frame
  planned, worker start / done, tracker consume start / end (per block, with the frame's radio stamps unwrapped to
  64 bits); lines handed out (rows 0, 20, 60, 120, 180, 240, 259, with their place in the sample ring); field
  callback, copy done, flip requested; flip thread woken, SETPLANE returned and the vblank count / time after it; a
  thread that records every vblank (DRM_IOCTL_WAIT_VBLANK); the display mode. Off, each hook is one test of a global.
- Radio time to host time: the lower envelope of (host arrival - frame end stamp), fitted for drift (the radio clock
  runs 8 ppm slow), plus the assumed 0.2 ms minimum transfer; a sample's own capture time from its place in the block.
- Display: what is on screen at each vblank is reconstructed from the flip records and the buffer each field was
  copied into; the scan time of a row from the mode's timing (assuming active video starts 25 lines after the vblank
  event).
- Standalone tools (not in the repository): `gputest.c` (section 3), `disptest.c` (modes, commit deadline, VOP2 frame
  length, 59.94 Hz mode; run with the receiver stopped, everything put back), an event model of the flip code, and
  the analysis scripts.
