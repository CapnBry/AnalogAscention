# Roadmap

Where the project stands and what still needs doing. Nothing here is promised by a date. The development branches
named below live in the development repository and are published as they are merged; until then, the release
(0.1.0-beta4) and `main` are what you can run; `main` runs the DMA path with antenna diversity by default.

## Done (in 0.1.0-beta4 and `main`)

- Analog receive mode on the VRX Pro next to HD, switched from the fpvOS menu, radio image in RAM only, automatic
  fall-back to HD; packaged for fpvOS (merged into fpvOS `next`), add-on bundle and test images.
- Software FM demodulator, line and field lock, NTSC and PAL colour from the TV standard, picture controls.
- Two-antenna selection diversity per video line on the standard path.
- Narrow filter with AUTO switching; weak-signal decoder; fade flywheel; fast acquisition; no false lock on an
  empty channel.
- 88 channels plus any frequency, auto search, HDMI at the screen's mode, on-screen menu, DVR with playback and
  reception log.
- Since the release, on `main`: faster lock and no false fades with transmitters that have no clamp (a tester's
  report).

## Done on `main` (2026-12-06), not in a release yet

### The DMA path with antenna diversity is the default

Decided on 2026-12-05 (the DMA path becomes the main path with every feature on it) and switched on 2026-12-06,
after the DMA build had overtaken the standard path in side-by-side use on the box. The standard path is unchanged and
stays as the fallback and as a menu choice.

| Phase | Content | State |
|---|---|---|
| 1. A correct picture on one antenna | timeline, gap bridging, colour, no sideways jumps, start-up drops | done; 72-minute soak in mode 43 |
| 2. Headroom | NEON timeline, the plan in the reader's thread, fewer hand-offs | done to 324 - 328 % of 400 % in mode 59 (340 % recording), 0 drops; the target of under 300 % with 25 % idle on every core is not reached |
| 3. Every feature on DMA | menu start, antenna hold, status lines, diagnostic capture, DVR (60 pictures/s, none skipped), LOW DELAY display (experimental) | done; the narrow filter is replaced in mode 59 by a host-side tracking filter that the CPU can run on only part of the frames |
| 4. Diversity on DMA | the radio decides before every line (image r7, now tb1) and swaps its chains at the tap inside the sync tip; the endless receive step removes the once-a-field restart hole | done: 3.2 h AUTO with 0 lost / 0 dropped frames |
| 5. The product's path | the default in settings, the mode switch and the packages; automatic fallback to the standard path; release check started the product's way | done on `main` (2026-12-06); testers' results open |

How the path is chosen: the settings file's `sample_path` (SIGNAL > Sample path) is DMA by default; files written
before settings version 8 held STANDARD for everybody and move to DMA once. `analogascention-ctl` loads
`analogascention-dmadiv.img` (else `analogascention-dmawide.img`, else the standard image) and tells the receiver
which path it loaded. If the DMA stream does not start, or two DMA runs in a row fail, the mode switch reloads the
radio with the standard image and the receiver runs the standard path until analog mode is stopped or the path is
changed in the menu ([packaging/fpvos/README.md](../packaging/fpvos/README.md)).

### Also merged

- Flight-safety fixes: a silent radio shows NO SIGNAL within 150 ms and the stream is asked for again; an engine
  thread stuck for 5 s restarts the receiver; the radio lost on USB is waited for (15 s) instead of ending in HD;
  counters that overflowed after 3 - 146 h; the standard path's colour phase after 20 minutes (NTSC); recordings
  split at 3.5 GiB, never overwriting, stopped cleanly when the card is full.
- The radio's receive step made endless in mode 59 (no restart hole once a field, no reloads), and the fix for the
  receive step that sometimes stopped restarting.
- The radio's temperature in MENU > INFO.
- Refresh Sync on by default.
- The image build's kernel at 1000 timer ticks a second, and the radio's interrupt on core 2 with DMA: LOW DELAY's
  margin 8.85 -> 3.3 ms, capture to HDMI 11.0 -> 5.4 ms.
- Weak signal in mode 59: load shedding (0 drops at weak-signal load) and the tracking filter driven by the Narrow
  filter setting.
- Sound on the DMA path: SIGNAL > Audio (off by default), proven with a synthetic subcarrier; the bench transmitter
  sends none.
- AFC moves in the endless receive step by a direct write of the radio's synthesizer (no restart, no loss of line
  lock: 0 re-acquisitions in 20 moves, was about 0.1 s in 5 of 12).
- Heat: an on-screen HOT / CPU mark from 70 °C and while the CPU clock is capped, and earlier load shedding while
  capped.

## In development

- **Narrow fusion**: a weak-signal narrow mode that reads both chains' samples at the same instants (two DMA
  channels, about ±3.5 MHz) and combines them (maximal ratio combining).
- **Radio watchdog**: a guard inside the radio image against a stuck receive loop. A line-time guard (development
  image r8: refuses line times far from the radio's clock, caps the deferred wait) is built and ran clean on the
  box, but garbage line times did not stall image r7 (the base of the shipped tb1) either; not shipped until the fault is shown.

Known open items on the DMA path:

- At a deep CPU clock cap (1104 MHz, heavy throttling) the line tracker cannot keep up (about 300 us per 272 us
  block): the picture stays locked but frames drop. The heat warning shows it; the tracker has nothing optional to
  shed.
- The radio's channel filter select without a restart (+-5 MHz) is a lab switch: worse than wide at C/N 11 - 12 dB
  (VTX pit mode); below 8 dB, where it might win together with a demodulator told the band, it is untested.
- CPU: one core has only a few percent idle in mode 59; the tracking filter runs on 5 - 12 % of the weak frames.
- LOW DELAY is experimental and off: its margin is set by worker threads that wait for a scheduler tick.
- The hand-cover test of mode 59 (one antenna covered in flight conditions) has not been run.
- PAL colour on DMA failed 2 of 7 synthetic runs; not tried live.
- A display mode change still costs 40 - 90 frames on DMA.

## Still to do

- **Field results.** Range against standard analog receivers in flight; glass-to-glass latency (camera LED to
  screen) to complement the inside-the-box numbers; reports from more units.
- **fpvOS release.** AnalogAscention in an fpvOS release, replacing this project's test images; the deeper
  integration inside fpvOS's receiver program (gehee/kestrel-gnd#21).
- **DVR.** Full-range recordings (today clamped to 16 - 235 while tagged full range).
- **Picture.** The remaining dots at the left edge with PER LINE diversity; dark patches on bright OSD lettering in
  the narrow filter with some transmitters.
- **Radio.** The narrow filter's stop band; level calibration in dBm ([HARDWARE.md](HARDWARE.md), "What is still unknown").
- **Ideas, not started.** Other AR8030 boxes ([PORTING.md](PORTING.md)).

## Not possible on this hardware

- Receiving analog and HD at the same time: there is one radio.
- Combining the two antennas (maximal ratio combining) at full bandwidth: the two chains can be read at the same
  instants only at the narrow rate (about ±3.5 MHz, black and white), which is what the narrow fusion work uses; at
  the wide rate selection is the best available ([DIVERSITY.md](DIVERSITY.md)).
- Sound on the standard path: the subcarrier folds into the picture at the loop's read rate.
