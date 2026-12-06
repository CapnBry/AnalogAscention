# Roadmap

Where the project stands and what still needs doing. Nothing here is promised by a date. The development branches
named below live in the development repository and are published as they are merged; until then, the release
(0.1.0-beta4) and `main` are what you can run.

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

## In development

### 1. DMA wide as the main sample path (branches `dmadata`, `dmadiv`)

The goal, decided on 2026-12-05: the DMA path becomes the receiver's main path with every feature working on it;
the standard path stays as a fall-back and stays unchanged. Phases and their state:

| Phase | Content | State |
|---|---|---|
| 1. A correct picture on one antenna | timeline, gap bridging, colour, no sideways jumps, start-up drops | done; 72-minute soak passed on the box |
| 2. Headroom | NEON, fewer hand-offs, cache-sized work, workers sleeping on futexes | in progress: about 350 - 360 % of 400 % CPU at a strong signal; target at most 80 % of the chip with recording on |
| 3. Every feature on DMA | menu start, antenna hold, narrow filter AUTO on one time axis, diagnostic capture, status lines, DVR | mostly done on mode 43; the narrow filter is not available in the paced mode 59 yet |
| 4. Diversity on DMA | radio-side antenna swap timed into the sync tip (mode 59) | built and working on the box with forced switching; hand-cover test and analysis of the final image's live runs open ([DIVERSITY.md](DIVERSITY.md)) |
| 5. Make it the product's path | capture-card comparison with the standard path and a reference receiver (strong, weak, moving, fades), latency, then the default switch, merge, tester beta | not started |

Known open items on the DMA path:

- CPU: in mode 59, cores 1 and 3 have only a few percent idle at a strong signal. Recording in mode 59 has not been
  measured yet, and a real weak signal (a transmitter in pit mode) made mode 43 drop frames.
- Weak signal in mode 59: no narrow filter there yet.
- PAL colour on DMA failed 2 of 7 synthetic runs; not tried live.
- A rare split of the top rows (about one frame in 2000) and lost-frame placement at weak signal.
- A display mode change still costs 40 - 90 frames on DMA.
- An unexplained one-second dip of the radio's read rate about once a minute in the newest images.

### 2. Refresh Sync on by default (branch `dmadiv`)

The screen's refresh follows the camera, so a field waits about 2.5 - 4.5 ms for its refresh instead of up to a
whole refresh (latency about 21 - 23 ms instead of up to 34 ms, TEAR-FREE). A "gentle" style changes the HDMI frame
length by at most one line at a time, about 110 times a minute, after an Adaptive-Sync monitor flickered with the
first version. Open: confirmation on more screens.

## Still to do

- **Field results.** Range against standard analog receivers in flight; glass-to-glass latency (camera LED to
  screen) to complement the inside-the-box numbers; reports from more units.
- **fpvOS release.** AnalogAscention in an fpvOS release, replacing this project's test images; the deeper
  integration inside fpvOS's receiver program (gehee/kestrel-gnd#21).
- **DVR.** Full-range recordings (today clamped to 16 - 235 while tagged full range).
- **Picture.** The remaining dots at the left edge with PER LINE diversity; dark patches on bright OSD lettering in
  the narrow filter with some transmitters.
- **Radio.** The receive step that sometimes stops restarting (the engine recovers; the cause is unknown); the
  narrow filter's stop band; level calibration in dBm ([HARDWARE.md](HARDWARE.md), "What is still unknown").
- **Ideas, not started.** A tracking filter for weak signals (estimated +2 - 3 dB at 5 - 7 dB C/N, about half a core);
  the sound subcarrier on the DMA path (not evaluated); other AR8030 boxes ([PORTING.md](PORTING.md)).

## Not possible on this hardware

- Receiving analog and HD at the same time: there is one radio.
- Combining the two antennas (maximal ratio combining): the two chains cannot be sampled at the same instant and
  the radio has no analog combiner; selection is the best available ([DIVERSITY.md](DIVERSITY.md)).
- Sound on the standard path: the subcarrier folds into the picture at the loop's read rate.
