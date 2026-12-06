# How it is put together

This page describes the whole receiver: the radio image, the two ways samples get from the radio to the host, the
engine's threads, the display, recording and the menu. The radio's internals (sample taps, filters, antenna swap,
DMA) are in [HARDWARE.md](HARDWARE.md); two-antenna reception in [DIVERSITY.md](DIVERSITY.md). On `main` the DMA
path with antenna diversity is the default and the standard path the fallback; the latest release (0.1.0-beta4)
still runs the standard path by default ([ROADMAP.md](ROADMAP.md)).

## Overview

```mermaid
flowchart LR
    subgraph radio["AR8030 radio (analog image in RAM)"]
        RF["2 antennas, 2 receive chains<br/>channel filter wide / narrow"] --> TAP[("sample tap<br/>8-bit I/Q")]
        TAP -->|"standard: CPU loop<br/>~8.7 M reads/s, pauses in blanking"| USB1[USB frames 'AAS3']
        TAP -->|"DMA: ~15-16 M reads/s<br/>no pauses"| USB2[USB frames 'AAD1']
    end
    subgraph host["RK3568 host (fpvOS)"]
        RD[reader] --> DM[FM demodulator<br/>workers]
        DM --> TR[tracker<br/>sync, fields, colour]
        TR --> DSP[display thread<br/>DRM planes]
        TR --> DVR[recorder<br/>RGA + MPP H.264]
        MENU[menu thread] --> DSP
        CTL[gain, AUTO filter, antenna,<br/>search, line timing]
    end
    USB1 --> RD
    USB2 --> RD
    CTL -.->|requests| radio
    DSP --> HDMI[HDMI]
```

| Layer | Directory | What it is |
|---|---|---|
| Radio image | `firmware/` | patches against [Open8030](https://github.com/gehee/Open8030); loaded into the radio's RAM at each analog start |
| Engine | `engine/` | radio link, tuning, gain, filter and antenna control, channel search, demodulator, tracker, colour; API in `aa_engine.h` |
| Application | `app/` | the program on the box: engine + menu + HDMI output (DRM/KMS) + keys + DVR + mode switch hooks |
| Menu | `ui/` | the on-screen menu, settings file and channel table; a library with no dependencies |
| Packaging | `packaging/` | Buildroot package; fpvOS mode switch (`analogascention-ctl`), start-up script, installer |
| Tools | `tools/` | replay (`rxfile`), benchmarks (`rxbench`, `acqbench`, `dmaperf`), log and capture analysis |

### Threads and cores

The RK3568 has four Cortex-A55 cores. Real-time work is pinned; everything else runs in the idle class so that it
can never delay a picture line.

| Thread | Standard path | DMA path (the default on `main`) |
|---|---|---|
| `aa-reader` | core 3, real-time: reads USB frames, places them on the time grid | core 3, real-time: reads USB frames; in the paced mode also builds the whole sample timeline |
| `aa-plan` | - | core 1, real-time: maps each read to its native sample index (the "timeline") |
| `aa-worker1..3` | cores 1 - 3: FM demodulation of whole frames, any worker any frame | the same, from the timeline's records; NEON throughout |
| `aa-track` | core 0, real-time: line and field lock, NTSC / PAL, colour, picture lines | the same |
| display | core 0, real-time: commits the newest complete field just before each refresh; Refresh Sync | the same; mode changes run on core 2 |
| gain, AUTO filter, line timing, search, antenna | housekeeping threads | the same, plus the antenna thread |
| menu, recorder, audio | idle class, cores 1 - 3 | the same |

CPU at a strong signal, % of one core (400 % = the whole chip), measured on the box over 30 s:

| | readers and timeline | workers | tracker | total |
|---|---|---|---|---|
| standard path | 25 | 206 | 68 | about 306 |
| DMA, free-running reads (mode 43) | 122 | 157 | 74 | about 360 |
| DMA, paced reads with diversity (mode 59) | about 105 | about 166 | 72 | 348 - 354 |

<p align="center"><img src="images/chart-cpu.png" width="640" alt="Host CPU per sample path"></p>

The box is memory-bound rather than compute-bound (32 KB of L1 per core, one shared 512 KB cache, no private L2),
which is why the work is organised in cache-sized chunks and why moving parts of it to the GPU or the radio's CPU
was judged not worth it ([LATENCY.md](LATENCY.md), "GPU" and "NPU").

## Radio side (`firmware/`)

The chip has no raw-sample output. The analog image reads the receiver's I/Q tap register in a tight loop on the
radio's own CPU (one read = 46 cycles at 400 MHz, so about 8.7 million reads a second of a 22.4 MS/s stream),
stamps every 15 reads with the cycle counter and sends the lot over USB. The normal frame program is replaced by
one long measurement step, so nothing in the radio freezes the tap; the receiver only switches off for about a
line once per field, and the host keeps that moment inside the vertical blanking. The capture loop has to pause to
write its buffer back and to hand USB frames over; the host tells the radio where the video's sync pulses are and
the radio takes every pause inside the horizontal blanking, on a fixed lattice, so each video line is sampled at
the same instants. Tuning and gain are register writes from the host, sent without a reply because every reply
costs the stream three video lines.

Host requests (all in `engine/aa_engine.c`): stream on/off and mode `0x0c5a0045`, bandwidth `0x46`, analog hold
`0x47`, gain `0x48` (not used in the measurement-step receive), masked register writes `0x4a`, line timing `0x4b`.

Antenna diversity: the box has two receive chains. In stream mode 27 the radio reads both once per USB frame (in
the frame's first line pause) and captures the next frame from the stronger one, switching only when the other is
25 % stronger; the chain of each frame is in its header (byte 26). The line timing request `0x4b` (no reply) also
carries the chain to hold, in bits 24..25 of its word 7: 0 = diversity, 1 = chain A, 2 = chain B. The engine sends
that within 0.2 s of `aa_set_antenna()`, without restarting the stream. Header byte 27 is the image's feature level
(1 = it understands those bits; images before it send 0 and ignore them), and the menu shows its Antenna row only
then.

Diversity schemes (radio image feature level 2, LSYNC word 7 bits 26..27, menu SIGNAL > RECEPTION > Diversity;
research/reception/REPORT.txt for why): 0 = FRAME, as above; 1 = LAST-LINE PROBE, the same probe in the frame's last
line pause, so the decision is one line old when the next frame starts instead of six; 2 = PER LINE, in every line's
pause (horizontal blanking) 2 reads of the other chain against the last 2 samples of this one, the same 25 % rule, and
the switch at once: the reads that follow come from the other register (16-bit reads of 0xe78 / 0xe76 through a pointer).
The stamps are written as in every other mode; the chain after each line pause travels in header byte 40 (bit k = the
chain after pause k+1) and byte 41 counts the switches; byte 26 bit 0 is the chain at the frame start and bit 1 marks
per-line mode. Everything outside the per-line capture function is byte for byte the image without it (same code, same
addresses), because moving the sample buffer by a few hundred bytes added a band of noise to every mode. The per-line read loop is instruction for instruction the chain-B loop, so the read period stays 46
cycles (a first version that put the chain into the stamp ran 10-12 cycles a stream line slow and lost colour on the
box). The host (`frame_v3.inc`) takes each line's chain from the byte-40 mask: that chain's DC offset, and the step
across a change (in the blanking) dropped.
Reception log (`engine/aa_rxlog.c`, DVR > Reception log): a CSV line per field next to each recording; `tools/rxlog_stats.py`.
Weak-signal assist and fade hold: `ardsp.h` (`ardsp_set_weak_assist`, `ardsp_set_fade_hold`). On below their
thresholds of estimated C/N whatever the menu says (byte-identical above them): the tracker's levels from the samples near
the levels already known (`rlev_mean`, ARDSP_RLEV), click repair in the demodulator (pass 3b, ARDSP_CR=3) and low-C/N sync
acquisition (`lowsync_on`, ARDSP_LOWSYNC).
Narrow receive filter (SIGNAL > RECEPTION > Narrow filter; research/firmware_re/DEEPDIVE.txt E): the measurement
step's channel filter is BB+0x9f8[10:8] (4 = +-8.7 MHz, 3 = +-4.3 MHz). `aa_engine.c` (`rx_tick`, gain thread) decides
(AUTO: C/N from each chain's level against that chain's own noise, which the receiver measures whenever there is no
carrier), and writes filter code and synthesizer word (LO 1 MHz instead of 3 MHz below the channel) in one no-reply
POKE right after a sweep hole; the radio takes both at the next hole. `ardsp_set_rxfilter` tells the demodulator the
LO step: while it is pending the plan widens its frequency ranges by it, and the tracker moves every absolute level
(sync, blanking, window centres) at the line where the sync tip shows up on the new level, so no line is lost
(`rf_step`, `rf_apply` in `ardsp.c`). The narrow profile, switched at the same line: the k = 3 steps' ranges kept
inside the filter's band (ARDSP_NBAND, `frame_v3.inc`), the OSD edge repair off, the softer luma filter (ARDSP_NLUMA),
click repair only below 10.5 dB of estimated C/N (ARDSP_NCR_CN) and a black-and-white picture (ARDSP_NCOLOUR: the filter passes one colour
sideband; that colour is further from the truth than none). ARDSP_NPROFILE=0: the prototype's picture. The same level shift carries the LO AFC (the tracked sync
tip held at 0.65 MHz above the LO, 2.65 narrow, +-50 kHz dead band, 300 kHz a step) and the stalled-step guard
(deep dive G1: no hole for a second, or a gain change without effect, checked against the live gain word; one POKE
with the engines held restarts the step).

## Engine (`engine/`)

- `aa_engine.c`: the radio link and the threads. Reader: one USB frame = six video lines; it fixes the frame's
  place on the time grid and queues it. Workers: FM demodulation of a frame (any worker takes any frame) straight
  into a ring. Tracker: horizontal lock on the sync edge, vertical lock on the equalising pulses, NTSC / PAL
  decision, picture lines and fields, colour. Housekeeping threads: gain, parking the receiver's off-time,
  line timing for the radio, the search.
- `ardsp.c` with `frame_v3.inc` spliced in (`splice.py`): the demodulator and tracker. The reads are irregular
  (two or three native samples apart, known exactly from the stamps), so the FM step between two reads has two or
  three candidate frequencies; the decision uses the read phase, the allowed range of each part of the line, and
  the neighbours.
- Sample path (`aa_config_t.sample_path`, `AA_SAMPLE_PATH=cpu|dma`; default CPU). CPU: the above. DMA (optional,
  needs the radio image built with `firmware/open8030-analog-dmawide.patch`, which the ctl loads as
  `analogascention-dmawide.img` when the setting asks for it; the older `analogascention-dmastream.img` if only that
  is there): the engine asks for STREAM mode 43, the 16-bit zero-copy stream of chain A (16.42 MS/s, frames 'AAD1'
  level 3 of 4032 reads, decoded wide on the timeline `dma_tl4.c` in the plan thread, the Narrow filter setting as on
  the CPU path); an image without it gets mode 29. Antenna B (held) is mode 29 of the same image (the 32-bit ring,
  tap BB+0xe74) with the narrow filter; AUTO stays on A there until the dual-antenna mode 53. Mode 29 (the older
  image, and B): the radio's DMA reads one chain's tap without line pauses, 16.15 MS/s in frames 'AAD1' of 4032
  reads. `frame_dma.inc` (included by `ardsp.c`, outside the splice)
  is its stage 1: time base from the frames' stamps, the native index of each read (k = 1 or 2 native samples a
  step, told from the step's frequency and a tracked read phase), de-duplication of the narrow codes' held values,
  then phase -> frequency on a 16.8 MS/s grid, luma / chroma filters and the 8.4 MS/s output the tracker takes
  unchanged. Diversity there is per field (a switch loses ~816 reads), timed into the vertical blanking. On an image
  without the DMA stream (it accepts the request but sends no 'AAD1' frame within 0.5 s) the engine runs the CPU
  path.
- Without a lock the tracker shows the demodulator's output on a free-running raster (snow), as an analog receiver
  does. A lock needs a sync pulse in the folded line and measurable sync edges; colour needs a coherent burst. The
  sync-pulse test counts only folded bins with samples of their own, away from the capture's line pause (on snow the
  samples next to a pause are not noise-like; `make snowtest` checks real snow from the box).

## The DMA path, "DMA wide" (the default on `main`)

What release 0.1.0-beta4 has: SIGNAL > Sample path DMA (EXPERIMENTAL) loads `analogascention-dmastream.img`, whose
DMA reads one chain in the narrow filter only (stream mode 29, above). Since then the DMA path has been rebuilt as
the main path, and on `main` it is the default (2026-12-06):

- **Stream mode 43, free-running.** Image `analogascention-dmawide.img`. The DMA controller reads chain A's tap as
  16-bit items straight into USB frame buffers ("zero copy"), about 16.4 M reads/s in frames of 4032 reads (about
  246 µs each). The wide filter (code 4) is decoded with colour. The radio's CPU only services the ring, stamps
  each frame with its cycle counter and probes chain B's level between blocks (about 17 % of its time).
- **Stream mode 59, paced.** Image `analogascention-dmadiv.img`. One DMA channel is paced by a borrowed peripheral
  handshake: bursts of 16 reads exactly 24 cycles apart, about 14.8 M reads/s. At the wide filter's rate the read
  clock and the native sample clock are then locked, so the native index of every read follows from the clock and
  a per-unit stamp; the host's timeline needs no search. Both antennas come through the same tap: the radio swaps
  its chains with one register bit, decided before every video line and written so that the switch lands in the
  sync tip ([DIVERSITY.md](DIVERSITY.md)). The engine asks for mode 59 when this image is present, otherwise mode 43,
  otherwise mode 29. In mode 59 the radio's receive step is made endless once the gain has settled: no restart hole
  once a field and no reload of gain and tuning; the host writes both chains' gain words itself and times a retune
  into the vertical blanking.

On the host the DMA frames go through a **timeline** stage before demodulation:

```mermaid
flowchart LR
    F["AAD1 frames<br/>reads + stamps"] --> T["timeline<br/>native index of every read<br/>(k = 1 or 2 natives a step)"]
    T --> G["gap bridging<br/>block changes, lost frames"]
    G --> W["workers: phase to frequency<br/>on the native 22.4 MS/s grid,<br/>luma / chroma filters"]
    W --> O["8.4 MS/s samples<br/>(the tracker's input,<br/>same as the standard path)"]
    O --> TR[tracker]
```

- **Timeline.** Each read is one or two native samples after the one before. In mode 43 the plan thread decides
  which, by a search over the read phase that uses the step frequencies and the frame stamps; the frame stamps also
  steer the time axis slowly (1/256 of the error a frame) so that it cannot drift. In mode 59 the decision is a
  fixed 125-state phase model run in the reader thread.
- **Gaps.** A block change every 4032 reads skips 5 - 6 native samples; they are filled on the native grid, and on
  still parts of the picture the previous field's value is kept. Lost frames (a full queue) are bridged by coasting
  the line timing at its measured spacing; up to about 100 ms the picture continues in place.
- **Same tracker.** The output is the standard path's 8.4 MS/s sample grid, so the tracker, colour decoder,
  display and DVR are shared. [DECODER_INTERFACE.md](DECODER_INTERFACE.md) documents the timeline's guarantees
  for anyone writing another decoder on it.
- **Weak signal.** At a low C/N the Narrow filter setting drives a host-side tracking filter on the wide stream in
  mode 59 (the radio's narrow filter would break the timeline there); when the workers fall behind, a frame's
  weak-signal stage is shed (`AA_DMA_SHED`) rather than letting the queue grow.

### How the path is chosen, and the fallback

| Step | What decides |
|---|---|
| settings | `sample_path` in `/etc/analogascention.conf` (SIGNAL > Sample path): DMA by default. A file older than settings version 8 holds STANDARD for everybody (the default then) and is read as DMA |
| mode switch | `analogascention-ctl` picks the radio image: `analogascention-dmadiv.img`, else `analogascention-dmawide.img`, else `analogascention-dmastream.img`, else the standard `analogascention.img`; `AA_SAMPLE_PATH=cpu\|dma` overrides; it tells the receiver what it loaded (`AA_PATH_LOADED`) |
| receiver | asks for mode 59, else 43, else 29; if none starts, the DMA stream "did not start": the receiver ends with exit 5 |
| fallback | on exit 5, or two failed DMA runs in a row (each within 5 min), the supervisor runs `analogascention-ctl fallback`: the radio reloaded with the standard image, no HD in between, the standard path until analog mode is stopped or the menu asks for DMA again; MENU > INFO shows "(DMA fallback)" |

Status on the box: mode 59 with antenna AUTO and the endless step ran 3.2 h unattended with 0 lost and 0 dropped
frames; CPU 324 - 328 % of 400 % (333 - 340 % recording); recording at 60 pictures a second takes every field.
Still open: CPU headroom (one core has a few percent idle), the tracking filter's CPU, PAL colour on DMA and a radio
watchdog ([ROADMAP.md](ROADMAP.md)).

## Application (`app/`)

- `drmout.c`: one NV12 plane for the picture (three buffers: on screen, committed, being filled; or lines written
  into the visible buffer for the lowest delay), scaled and placed by the display hardware (4:3, stretched, zoom, from
  the mode in use); one ARGB8888 plane above it for the menu (at most 1280x720, scaled up beyond: a 1920x1080 menu buffer's redraw copies cost dropped blocks and display drops, measured 2026-11-30); the connector
  probed for real (as DRM master), its EDID identity; a mode change at run time (a new primary buffer for a new size).
  Brightness, contrast, saturation and hue are properties of the HDMI connector.
- `modepick.c`: the display mode from the screen's list (native size at the camera's rate, else 1080p, else 720p;
  the rate by the standard), and the menu's list. `vlock.c`: the display lock's logic (any mode; every second vblank
  at 120 Hz in flip mode; a self-check that lets go when it cannot pull in). Both are tested on the PC
  (`app/tests/`, `make apptest`).
- `main.c`: field copy (mirror, flip, negative), the display thread (commits the newest complete field a fixed time
  before each vblank; optionally holds the refresh in step with the camera, Refresh Sync / `AA_VSYNC_LOCK`, through
  the board's frame-length hook; sets every display mode, others post requests), the screen watch (hot-plug uevents,
  the screen's identity over DDC through the board's `display` hooks, idle class), the key thread (25 ms), the menu
  thread. Timing and delays: `docs/LATENCY.md`.
  The menu thread runs in the idle scheduling class and draws into ordinary memory, then copies into the visible
  menu buffer: a menu redraw never takes time from the demodulator and never delays a video frame.
- `audio.c`: the HDMI sound output, fed digital silence (an HDMI stream with no sound at all leaves some sinks and
  capture devices with an undefined sound track). Kernel PCM interface, 48 kHz stereo, a 200 ms period, run free
  (the kernel silences what was played, so a late writer costs nothing); one idle-class thread on cores 1-3, five
  wakeups a second, 0.1 % of a core (measured). `audio_push()` takes real sound into the same stream.
  With SIGNAL > Audio ON (`audio_live()`): the same thread and device with 5 ms periods, fed the engine's
  `aa_audio_read()` (the transmitter's sound subcarrier, `engine/dma_audio.inc`, Sample path DMA) every 4 ms, the
  buffer held near 15 ms by trimming the engine's resampler.

## Recording and playback (`app/dvr.c`, built in with MPP)

```
 tracker (core 0, FIFO)            recorder thread (idle class, any core)               card
 on_field ─► dvr_rec_field ─► queue of 24 fields ─► RGA: 720x240 -> 640x480 ─► MPP H.264 ─► moof+mdat every
             (copy, 0.2 ms)   (DMA buffers)          (2D engine, 3 ms, sleeps)   (VEPU)      key picture (0.5 s)

 card ─► reader (sample table) ─► MPP decoder (VDPU) ─► on_play_frame: copy into the hidden picture buffer, flip
```

- A recording is what the screen shows: each field squeezed from 720 to 640 samples across and stretched to twice
  its lines, 640 x 480 square pixels, 4:3, at the field rate (60000/1001 or 50 pictures a second), mirrored and
  flipped like the screen. H.264 High profile, VBR at the DVR quality setting (4, 6 or 8 Mbit/s), a key picture
  every half second. The colour description (full-range BT.601: SMPTE 170M, or BT.470BG for PAL) is in the
  stream's VUI and in the file (`colr`), square pixels in `pasp`.
- The file is a fragmented MP4 written by a small writer of its own: `ftyp`, `moov` without samples, then one
  `moof` + `mdat` per group of pictures. Nothing has to be rewritten at the end, so a file cut off anywhere (power
  cut, full card) plays up to its last complete group. On closing, the total length is written into the header
  (`mehd`): players show it, and the recordings list reads it with one small read per file instead of walking the
  fragments. The file is synced to the card once a second by a thread of its own; without that the kernel keeps up
  to 30 s of it in memory, and exFAT's directory entry (the file's length) with it.
- Scaling is the 2D engine's (RGA, `librga.so.2`, looked up with `dlopen` when a recording starts). It takes only
  memory it can map in one piece, so the queue's fields are DMA buffers from MPP's allocator; the picture thread's
  copy into them costs it about 0.2 ms a field. Without librga the recorder scales on the CPU (`scale_cpu`, after
  copying the field out of the uncached queue): 5.5 ms of CPU a picture, which kept about 37 pictures a second
  without a signal; a fallback, not a way to run.
- The colour description, frame rate and aspect were checked with ffprobe on the PC: 640 x 480, SAR 1:1, DAR 4:3,
  `color_range=pc`, `smpte170m` for space, transfer and primaries, 60000/1001; every frame decodes; a copy cut at an
  arbitrary byte decodes up to the cut.
- A file that was not closed (power cut, full card) has no length in its header: the list counts its pictures once
  and writes the length there (keeping the file's time), so it is slow to list only once. 200 files: 0.65 s with
  cold caches (0.1 s warm); 200 uncounted three-second files: 3.0 s the first time.
- The file keeps time: every field offered adds its own period (1001 or 1200 ticks of 1/60000 s, by its row count)
  to the recording's clock, and a field the recorder could not take lengthens the picture before it (per-sample
  durations in `trun`). A recording through a loss of signal (snow, NTSC raster), a change of standard, or a
  recorder that falls behind still plays at the right speed.
- CPU per picture (measured without a signal, 30 s): recorder thread 0.84 ms (RGA call 0.30, encoder calls 0.39,
  file 0.10), the codec library's thread about 0.45 ms, the sync thread 0.05 ms; the picture thread's copy into the
  queue 0.16 ms a field. The recorder, its sync thread and the codec's threads run in the idle class on any core
  (set up at normal priority, then moved; see `dvr_sched`). The SD card, RGA and codec interrupts belong off core 0
  (the mode switch moves them to core 1).
- Cost to the receiver: not settled. In 20 s runs with a signal the receiver dropped blocks while recording (about
  100 to 200 against 0 without recording; the queue and copy alone: 0, adding the RGA: 13, adding the encoder: 18,
  adding the file: the rest). The engine's block queue rides out about 10 ms; a latency probe (one real-time thread
  per core, without a signal) saw no stall over 0.3 ms on cores 1 to 3 while recording, so the cause is not yet
  known. `AA_DVRTEST`, `AA_DVRSCHED`, `AA_DVRSYNC` in `dvr.c` are the switches for finding it.
- A full card or an unwritable directory ends the recording cleanly (`dvr_rec_active()` drops to 0); the picture
  thread never waits for the recorder: a full queue drops the field and counts it. A recording is not started with
  less than 64 MB free. On stop, fields still queued are left (at most 400 ms), so stopping never waits long.
- The player reads the file's sample table, feeds the hardware decoder at each picture's own duration and hands each
  picture to the application, which copies it into the hidden picture buffer and flips it in with a 640 x 480 source
  rectangle (`drmout_plane_show_src`); at the end it drains the pictures the decoder still holds. Seeks go to the
  key picture at or before the wanted second. About 1.4 ms of CPU a picture (player thread 0.65 ms, the rest the
  decoder library's threads). A recording is not played while one is being made, and REC does nothing while a
  recording is on screen: a flight is never recorded unseen, and the live picture is never replaced while recording.
- Test hook lines for all of it (`/tmp/analogascention-cmd`, read only with `AA_DEBUG_HOOKS=1`): `rec`, `list`,
  `play [N]`, `pause 0/1`, `seek S`, `pos`, `playstop`; see `cmd_if_asked` in `main.c`.

## Menu (`ui/`)

Pure software, no dependencies: `ui_key()` for presses, `ui_tick()` with the receiver's state, `ui_draw()` into a
surface when something changed. It owns the settings file and the channel table. See `ui/NOTES.md`.
