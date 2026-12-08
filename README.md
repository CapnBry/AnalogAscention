# AnalogAscention

**An analog 5.8 GHz FPV video receiver, implemented in software on a digital HD ground station.**

`release 0.1.0-beta6 (public beta)` · `DMA sample path with diversity by default` · `hardware: Caddx Ascent VRX Pro (Artosyn AR8030 + Rockchip RK3568)` ·
`runs on: fpvOS` · `licence: GPL-3.0-or-later`

<p align="center">
  <img src="docs/images/live-colour.jpg" width="440"
       alt="A live analog NTSC picture with a flight controller's OSD, received by AnalogAscention and captured from the box's HDMI output">
  <br>
  <sub>A live analog NTSC picture with the flight controller's OSD, as it leaves the box's HDMI port
  (HDMI capture card, strong signal, cropped).</sub>
</p>

The Caddx Ascent VRX Pro is a digital HD FPV ground station. Its radio, the Artosyn AR8030, was built for an OFDM
digital link and has no analog video receiver. AnalogAscention turns it into one anyway: a small patch to the open
radio firmware [Open8030](https://github.com/gehee/Open8030) makes the radio stream its raw receive samples over its
internal USB link, and everything an analog receiver chip normally does in hardware is done in software on the box's
quad-core ARM processor: FM demodulation, line and field synchronisation, NTSC and PAL colour decoding, antenna
diversity, automatic gain and filtering. The picture goes out over HDMI at the screen's own resolution, with an
on-screen menu, an 88-channel band scan and a DVR. Analog mode runs next to the box's normal HD mode on
[fpvOS](https://github.com/gehee/fpvOS) and is switched in and out from the menu; nothing is flashed.

<p align="center">
  <img src="docs/images/signal-chain.svg" width="920"
       alt="Signal chain: antennas, the radio's RF front end and channel filter, the sample taps read either by the radio CPU (standard path) or by DMA (the default), USB to the host, reader, FM demodulator, tracker and colour decoder, then the display and the DVR">
</p>

## Contents

- [Status at a glance](#status-at-a-glance)
- [How it works](#how-it-works)
- [Measured results](#measured-results)
- [Hardware and install](#hardware-and-install)
- [Using it](#using-it)
- [Compared with a standard analog receiver](#compared-with-a-standard-analog-receiver)
- [Safety and limits](#safety-and-limits)
- [FAQ](#faq)
- [Roadmap](#roadmap)
- [Documentation](#documentation)
- [Building and contributing](#building-and-contributing)
- [Credits and licence](#credits-and-licence)

## Status at a glance

**Stable** means released and flown with; **beta** means released, working, but still being tuned from testers'
reports; **on `main`** means it is merged, works on the box and is measured there, and is not in a release yet;
**in development** means it works on the box on a development branch (named below) and is not merged yet.

| Area | Feature | Status |
|---|---|---|
| Reception | FM demodulation of the radio's raw samples, 4900 - 6000 MHz in 1 MHz steps, 88 channels in 11 bands | stable |
| | Automatic gain, automatic fine tuning (±3 MHz), NTSC / PAL detection | stable |
| | Two-antenna selection diversity, decided in every video line (standard path) | beta (0.1.0-beta4) |
| | Narrow filter with AUTO switching at the edge of range | beta (0.1.0-beta4) |
| | Weak-signal decoder (robust levels, click repair, low-signal sync) and fade flywheel | beta (0.1.0-beta4) |
| | Auto search over 88 channels in 7.8 s, listing only channels with a real video picture | stable |
| Picture | NTSC colour from the TV standard (no per-camera tuning) | stable |
| | PAL colour | beta (checked with one PAL camera) |
| | Picture controls in the decoder (brightness to white balance), presets, 4:3 / 16:9 / zoom | stable |
| Output | HDMI at the screen's native mode, 59.94 / 50 Hz by the camera, hot-plug | stable |
| | Refresh Sync: the screen's refresh locked to the camera for a steady, lower delay | beta (0.1.0-beta5), on by default (hidden in 0.1.0-beta4) |
| | HDMI mode from the screen's EDID: the least-delay mode the screen lists (AR glasses: their own 120 / 90 / 60 Hz), Refresh Sync only where the screen takes it, SIGNAL > HDMI test | on `main` (0.1.0-beta7) |
| | Display LOW DELAY: rows put on the screen as they come, a margin ahead of the scan-out, whole fields per refresh | in 0.1.0-beta5, experimental, off by default |
| DVR | H.264 MP4 recording with the hardware encoder, playback on the box, reception log | stable (known issue: levels, see [limits](#safety-and-limits)) |
| Sample path | **DMA path, "DMA wide"**: the radio's DMA engine reads the tap twice as fast, no pauses, wide filter with colour | beta (0.1.0-beta5), **the default** |
| | Antenna diversity on the DMA path: the radio decides before every line and swaps its chains at the tap inside the sync tip | beta (0.1.0-beta5), the default (stream mode 59, radio image `analogascention-dmadiv.img`) |
| | **Standard path**: radio CPU reads the sample tap, line-locked pauses | stable; the default in 0.1.0-beta4; from 0.1.0-beta5 the automatic fallback and a menu choice |
| | Flight-safety watchdogs: silent radio, stuck engine thread, radio lost on USB, long recordings | beta (0.1.0-beta5) |
| | USB video: the picture as a USB webcam on the box's USB-C port (SYSTEM > USB video) | experimental in 0.1.0-beta6, off by default |
| System | fpvOS integration: menu row, mode switch, automatic fall-back to HD | merged into fpvOS `next`; test images published here |
| Audio | the analog audio subcarrier | not recoverable on the standard path; on the DMA path a decoder is in 0.1.0-beta5 (SIGNAL > Audio, off by default), proven only with a synthetic subcarrier so far ([why](#safety-and-limits)) |

The full list of what is open, with branches, is in **[docs/ROADMAP.md](docs/ROADMAP.md)**.

## How it works

A detailed walk-through is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and, for the radio itself,
[docs/HARDWARE.md](docs/HARDWARE.md). In short:

### 1. The radio (AR8030, analog image)

When analog mode starts, the box's radio driver loads a patched [Open8030](https://github.com/gehee/Open8030) image
into the radio's RAM instead of the HD firmware. The patch replaces the radio's normal frame program with one long
receive step tuned to the analog channel. In that step:

- each antenna feeds its own receive chain (LNA, mixer, ADC); both chains share one synthesizer. The digital
  channel filter can be set wide (±8.85 MHz, which passes the colour subcarrier) or narrow (±5 MHz, less noise at
  the edge of range, black and white);
- after the filter, each chain's latest I/Q sample (8-bit I, 8-bit Q) can be read from a register, the
  **sample tap**. The radio has no raw-sample interface; reading the tap is the only way to get samples out;
- the host tunes the radio, sets gain and filter, chooses the antenna and tells the radio where the video's sync
  pulses are, all with small register-write requests over USB.

There are two ways to read the tap, and the project has both:

| | Standard path (0.1.0-beta4's default; the fallback from 0.1.0-beta5) | DMA path, "DMA wide" (the default from 0.1.0-beta5) |
|---|---|---|
| Who reads the tap | the radio's CPU, in a tight loop | the radio's DMA controller, from the tap into a ring of USB buffers |
| Read rate | one read every 46 - 48 CPU cycles at 400 MHz: about 8.6 - 8.7 M reads/s | one read every ~24 cycles: 14.8 - 16.4 M reads/s depending on the mode |
| Gaps | the loop pauses to hand buffers to USB; the host steers every pause into a line's horizontal blanking | no pauses; a block change every 4032 reads leaves a gap of a few samples, rebuilt on the host from the stamps |
| Filter | wide, or narrow with AUTO switching | wide with colour; at a weak signal the Narrow filter setting drives a host-side tracking filter instead (CPU-limited, see the roadmap) |
| Antenna diversity | the loop compares both antennas in every line pause and continues on the stronger one | the radio compares the antennas before every line and swaps its two chains at the tap with one register bit, inside the line's sync tip |
| Host CPU at a strong signal | about 306 % of one core (of 400 %) | about 325 % (mode 59 with diversity), 340 % while recording |

Why a second path: the DMA controller reads twice as fast and without pauses, so the host sees most of the
radio's native samples at exactly known times instead of an irregular two-or-three-sample stride. Offline, on
synthetic test signals, that gives about 2 dB less noise and a quarter of the sync-edge jitter. On the box the
results so far are closer: on a still scene at a strong signal the newest DMA mode matches the standard path's
temporal noise, with slightly paler colour. It also makes antenna switching inside the radio possible without
line pauses. Its cost is host CPU: about 20 points more than the standard path.

Since 2026-12-06 the DMA path with antenna diversity is the default on `main`: the mode switch loads the diversity
image and the receiver runs stream mode 59 whenever the radio image supports it. The standard path is kept
unchanged as the fallback: the receiver goes back to it by itself when the DMA stream does not start or a DMA run
fails twice in a row, and SIGNAL > Sample path STANDARD chooses it (the receiver restarts, about 30 s). Settings
files written before this change held STANDARD for everybody, because it was the default; they move to DMA once.

### 2. The host (RK3568, engine)

- **Reader**: takes each USB frame, places it on a continuous time axis from the radio's cycle-counter stamps.
- **FM demodulator**: the frequency of an FM signal is the rate of change of its phase. The reads are irregular
  (two or three native samples apart on the standard path), so the demodulator turns each step's phase change into
  a frequency using the exact time between reads from the stamps, resolves the ambiguity from the allowed range of
  each part of the line, and filters the result into luma and chroma.
- **Tracker**: locks horizontally on each line's sync edge and vertically on the equalising pulses, decides NTSC or
  PAL, follows the black level per line, and keeps the timing running through a short drop-out (the fade flywheel)
  instead of locking onto noise.
- **Colour**: phase and amplitude from each line's own colour burst through a second-order loop; PAL's line-by-line
  V switch from a flip-flop voted by the bursts. Picture controls are folded into the decoder's tables, so they cost
  nothing per pixel. See [docs/COLOUR.md](docs/COLOUR.md).
- **Control threads**: gain, AUTO narrow filter (decided every 10 ms), antenna choice, channel search, and the line
  timing sent back to the radio so that its pauses or antenna switches land in the blanking.

### 3. Display, recording and menu (app)

- **Display**: the picture is an NV12 plane scaled by the display controller; the menu is an ARGB plane above it,
  drawn by an idle-priority thread so it never takes time from the picture. TEAR-FREE commits the newest complete
  field just before each refresh; LOWEST DELAY writes lines into the visible buffer as they arrive. Refresh Sync
  stretches or shortens the HDMI frame by a line at a time so the screen's refresh follows the camera.
- **DVR**: the 2D engine (RGA) scales each field to 640 x 480, the hardware encoder (MPP) makes H.264, and a small
  fragmented-MP4 writer puts it on the SD card so that a file cut off by a power loss still plays.
- **Mode switch**: a control script stops the HD program, loads the analog radio image, starts the receiver, and
  returns to HD on request or by itself if anything fails.

## Measured results

All numbers are from one VRX Pro unless stated. "Box" means measured live on that unit; "offline" means measured
on real recordings of the radio's sample stream, replayed through the same decoder. Sources and conditions are in
the linked documents and the [changelog](CHANGELOG.md).

<p align="center">
  <img src="docs/images/chart-latency.png" width="720" alt="Latency chart: capture to HDMI out per display mode">
</p>

| What | Result | How |
|---|---|---|
| Latency, capture to HDMI out, TEAR-FREE | 19 - 36 ms without Refresh Sync; 21.0 - 21.8 ms with it | box, receiver time stamps ([LATENCY](docs/LATENCY.md)) |
| Latency, LOWEST DELAY | about 10 ms mean; 4.4 ms with Refresh Sync | box, as above. Refresh Sync is hidden in the release and on by default on the development branch |
| Receiver's own processing | about 2 ms of the above; the rest is waiting for the display | box |
| Diversity under a moving shadow | fields locked: 88.6 % per-line diversity, 73.7 % per-frame, 20.5 % one antenna | box, 2026-12-03 ([DIVERSITY](docs/DIVERSITY.md)) |
| Narrow filter at the range edge | temporal noise 12.2 (narrow) against 28 - 56 (wide); 0 lock losses in 58 s against 29 and more | box, C/N 7 - 9 dB, still scene |
| Weak-signal decoder | +0.4 to +6.1 dB luma PSNR at 10 down to 4 dB C/N; lock held down to 4 dB instead of 6 | offline, four recordings with added noise |
| Back after a drop-out of 0.3 - 3 s | picture in place and in colour in the first captured frame | box, HDMI capture at 60 fps |
| Cold start to a correct picture | 79 - 136 ms (median per recording) | offline |
| Channel change | picture 79 and 110 ms after the retune | box, two hops |
| Auto search, 88 channels | 7.8 s | box |
| False lock on an empty channel | 0 s in 10 minutes per filter mode | box |
| HD to analog picture | about 14 s (radio firmware reload) | box |

<p align="center">
  <img src="docs/images/chart-diversity-box.png" width="560" alt="Diversity chart: fields locked per scheme">
  &nbsp;
  <img src="docs/images/chart-weak-signal.png" width="420" alt="Weak-signal decoder chart: PSNR gain against C/N">
</p>

<p align="center">
  <img src="docs/images/range-edge-wide-narrow.jpg" width="720"
       alt="The same scene at the range edge: wide filter on the left, narrow filter on the right">
  <br>
  <sub>The same still scene at the edge of range (VTX in pit mode, C/N 7 to 9 dB), HDMI capture. Left: wide filter,
  colour noise everywhere. Right: narrow filter, a usable black-and-white picture.</sub>
</p>

The DMA path with antenna diversity (stream mode 59, the default on `main`), measured on the box unless stated:

| What | Result | How |
|---|---|---|
| Endurance, mode 59 antenna AUTO with the endless receive step | 3.2 h unattended: picture locked 11650 of 11650 s, 0 lost and 0 dropped frames, radio at 55 °C | box, strong signal |
| Antenna changes | 97.6 % of about 4500 forced changes inside the sync tip (+2.7 µs after the sync edge); no torn rows on the capture card | box, HDMI capture |
| Diversity outage, fading model at 14 dB C/N, 3 / 10 / 30 m/s | one antenna 14 - 15 %; standard path 2.1 / 2.0 / 2.7 %; DMA mode 59 2.3 / 2.6 / 3.5 % | simulation ([DIVERSITY](docs/DIVERSITY.md)) |
| Latency, capture to HDMI out, TEAR-FREE with Refresh Sync | 23.9 ms median (LOW DELAY, experimental and off by default: 11.0 ms; 5.4 ms with the image build's 1000 Hz kernel) | box, 1080p59.94 |
| Host CPU at a strong signal | 324 - 328 % of 400 %, 333 - 340 % while recording (standard path about 306 %) | box ([ARCHITECTURE](docs/ARCHITECTURE.md#threads-and-cores)) |
| DVR to the SD card, 60 pictures/s | 10.6 min: 38073 pictures, none skipped, 0 lost / 0 dropped frames, the file decodes whole | box |
| Release check, started the product's way (an existing settings file, 1000 Hz kernel) | DMA mode 59 chosen by default; 10.9 min antenna AUTO recording to the SD card: 0 lost / 0 dropped frames, 39303 pictures, none skipped, capture-card frames clean; a forced DMA start failure fell back to the standard path without HD; STANDARD from the menu ran the standard path | box, HDMI capture |
| Weak signal: tracking filter | +2.5 - 3 dB of threshold on recordings with added noise; live the box's CPU runs it on 5 - 12 % of the frames (load shedding keeps 0 drops) | offline / box |

**Not measured yet:** range against a standard analog receiver in the field, and glass-to-glass latency (camera to
screen). Both are on the [roadmap](docs/ROADMAP.md).

## Hardware and install

| Box | State |
|---|---|
| Caddx Ascent VRX Pro (RK3568, 4 x Cortex-A55; AR8030 on internal USB), fpvOS 2026.10.beta4 and later | supported; developed and measured on one unit, run by a few testers |
| Caddx Ascent VRX (regular) | not expected to work: the receiver needs about three fast CPU cores |
| Other AR8030 boxes | not tried; [docs/PORTING.md](docs/PORTING.md) lists what a board needs |

Tested with: an HDMI monitor at 1440p, 1080p and 720p, a USB HDMI capture stick; NTSC and PAL analog FPV cameras;
a TBS Unify Pro32 Nano VTX; BetaFPV Air / C03 cameras (a tester).

**Quick start** (details and the other ways to install in [docs/INSTALL.md](docs/INSTALL.md)):

1. Download the test image from [Releases](https://github.com/abdukir/AnalogAscention/releases) (for 0.1.0-beta6:
   [`fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta6.img.xz`](https://github.com/abdukir/AnalogAscention/releases/download/v0.1.0-beta6/fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta6.img.xz)).
2. Flash it to a microSD card as you would an fpvOS release
   ([fpvOS install guide](https://github.com/gehee/fpvOS/blob/main/docs/INSTALL.md)) and boot. The box comes up in HD.
3. fpvOS's menu > RADIO > Analog Receiver. After about 15 s the analog picture appears; OK opens the channel panel.
4. Back to HD: the receiver's SYSTEM > Back to HD, or a power cycle.

On an fpvOS card you already use, the add-on bundle (`analogascention-<version>-fpvos-addon.tar.gz`) adds four
files with `install-addon.sh`. People who build fpvOS can enable the Buildroot package. The package and the menu
row are merged into fpvOS's `next` branch (gehee/fpvOS#19, gehee/kestrel-gnd#16); a deeper integration inside
fpvOS's own receiver program is under review (gehee/kestrel-gnd#21).

## Using it

- **Keys**: OK opens the channel panel (88 channels, AUTO SEARCH, frequency editor, menu), REC records, ESC shows
  the channel banner. The arrows do nothing in live view, so a bumped key never changes the channel in flight.
- **Menu**: five tabs (CHANNEL, PICTURE, SIGNAL, DVR, SYSTEM) with a help line under every row. Every row, its
  range and default: [docs/FEATURES.md](docs/FEATURES.md).
- **Banner and readouts**: band, channel, frequency, signal bars and C/N in dB, standard, antenna; a NO SIGNAL
  marker over black-and-white static; a Signal details page.
- **Start-up**: ALWAYS HD (default) or REMEMBER, which starts the box in analog mode if it was switched off in it.

<p align="center">
  <img src="docs/images/ui-channels.png" width="333" alt="The channel panel: 11 bands of 8 channels">
  &nbsp;
  <img src="docs/images/ui-menu-picture.png" width="245" alt="The menu, PICTURE tab, editing Aspect">
  <br>
  <sub>The channel panel and the PICTURE tab, rendered by the menu library's test (<code>make test</code>): the same
  drawing code as on the box, with a test picture behind.</sub>
</p>

<p align="center">
  <img src="docs/images/ui-search.png" width="560" alt="The auto search result screen">
  &nbsp;
  <img src="docs/images/no-signal.jpg" width="360" alt="The NO SIGNAL screen over black-and-white static">
  <br>
  <sub>Left: the auto search result (menu test, sample data). Right: no transmitter: static, the NO SIGNAL marker
  and the signal bar (HDMI capture).</sub>
</p>

Problems: **SYSTEM > Diagnostic capture** with the problem on screen saves one second of the raw radio signal and
the receiver's state as a `.zip`; attach it to an [issue](https://github.com/abdukir/AnalogAscention/issues/new/choose).
The checklist for testers is [docs/TESTING.md](docs/TESTING.md).

## Compared with a standard analog receiver

"Standard" means a typical RX5808-class module or a goggle receiver module with diversity. Where the right column
says *measured*, it was measured on the box under the conditions given above; nothing was measured head to head
against another receiver except the colour look.

| | Typical analog VRX | AnalogAscention on the VRX Pro |
|---|---|---|
| How it receives | an FM video demodulator chip; composite out | the radio's raw samples, demodulated in software |
| Output | composite video | HDMI at the screen's resolution and the camera's rate |
| Receiver latency | practically none | TEAR-FREE with Refresh Sync about 24 ms on the DMA path (21 ms on the standard path; 19 - 36 ms without Refresh Sync), about 11 ms LOW DELAY (experimental), *measured* inside the box. **The standard VRX is better here.** |
| Time to a picture | seconds from power-on | about 14 s from HD (radio firmware reload). **The standard VRX is better here.** |
| Channels | 40 - 48 on most | 88 in 11 bands, plus any frequency 4900 - 6000 MHz |
| Band scan | RSSI per channel | 88 channels in 7.8 s, only channels with a real picture listed |
| Diversity | two receivers, switched | two chains, selection in every video line |
| Weak signal | depends on the module | narrow filter, weak-signal decoder, fade flywheel. Range against a standard VRX not measured yet. |
| Signal readout | RSSI | carrier to noise in dB per antenna chain |
| Sound | yes | **no**. **The standard VRX is better here.** |
| Picture controls, menu, DVR | on goggles: some; on modules: none | full set in the decoder, on-screen menu, H.264 DVR with playback |
| HD digital | no | the same box keeps its HD mode, one menu row away |

## Safety and limits

**Safety.** The analog radio image is only ever loaded into the radio's RAM; nothing is written to the radio's
flash or the box's internal memory, and HD mode is not changed. Analog mode only receives. If the radio does not come
up, or the receiver stops three times, the box goes back to HD by itself. If the DMA path does not start or keeps
failing, the receiver falls back to the standard path by itself (MENU > INFO then shows "(DMA fallback)" after the
radio image). On `main` the receiver also guards against a silent radio (NO SIGNAL within 150 ms instead of a frozen
picture, the stream asked for again), a stuck engine thread (restart after 5 s without a field), the radio dropping
off USB in flight (it waits 15 s for it instead of giving up), counters that overflowed after hours, and recordings
that fill the card or pass 4 GiB. The fpvOS menu row refuses to switch modes while the aircraft is armed; do not
switch modes in flight.

**Limits.**

- **No sound in practice yet.** The audio subcarrier sits 6.0 / 6.5 MHz from the video carrier. On the standard
  path's sample stream it folds into the picture and cannot be recovered. The DMA path carries it, and `main` has a
  decoder (SIGNAL > Audio, off by default), but it has only been tried with a synthetic subcarrier.
- **Heat.** The box's SoC throttles at 75 °C; a long session in a hot place can cost frames. Since 0.1.0-beta5 the live
  picture shows a HOT / CPU mark top left from 70 °C and whenever the CPU clock is capped; at a deep cap (1104 MHz)
  the DMA path still loses frames.
- **Latency** is higher than a plain analog receiver's, because the HDMI chain waits for the display.
- **Switching modes takes about 15 s**, because the radio firmware is reloaded each way.
- **One unit measured.** A few constants were measured on the development unit; other units are expected to behave
  the same.
- **Known issues in 0.1.0-beta6**: some small specks remain at a medium to weak signal on the DMA path (from the FM
  signal's own noise; far fewer than in the earlier candidates since radio image tb1 and the hole fix);
  frames are lost at a deep CPU clock cap (1104 MHz, see Heat); PAL on the DMA path has been checked live on the
  bench with a PAL camera, not yet in flight; Display LOW DELAY is experimental and off; DVR files are clamped to video levels
  (16 - 235) while tagged full range, so players crush blacks slightly; the radio has no watchdog of its own yet (a
  line-time guard was built and tested, but the fault it guards against has not been reproduced); USB video (SYSTEM > USB video) is experimental and off by
  default: its effect on the HDMI picture while it streams has not been measured yet.

## FAQ

**Does it change anything on my box?** It adds files to the SD card. The radio image is loaded into RAM only;
nothing is flashed. Put your old card back and the box is as before.

**Can I use it with my goggles?** With goggles that have an HDMI input, yes, like any HDMI screen. Goggles with only
a composite input would need an HDMI-to-composite converter, which adds its own delay.

**Is it as good as my goggle module?** Picture and colour were compared with two analog receivers on a recording;
range and latency have not been compared head to head yet. If you can compare, please report
([docs/TESTING.md](docs/TESTING.md)).

**Why does switching take 15 seconds?** The radio's firmware is reloaded each way: the analog image on the way in,
the normal HD firmware on the way out.

**What happens if analog mode crashes?** The receiver is restarted; if the DMA path keeps failing it falls back to
the standard path; if the receiver keeps failing the box goes back to HD by itself.

**Which sample path am I on?** SIGNAL > Sample path shows the setting (DMA by default); MENU > INFO shows the radio
image loaded (`analogascention-dmadiv.img` for DMA with diversity, `analogascention.img` for the standard path).

## Roadmap

The short version; the full list with branches and exit criteria is [docs/ROADMAP.md](docs/ROADMAP.md).

1. **Release the DMA default** (on `main` since 2026-12-06: DMA with antenna diversity, the standard path as the
   fallback) to testers, with field results: range against standard receivers, glass-to-glass latency, more units.
2. **Weak signal on the DMA path**: a narrow mode that combines both antennas' samples (in development), and CPU
   for the tracking filter.
3. **Radio and box safety**: a watchdog inside the radio image (the on-screen heat warning is on `main`).
4. **fpvOS release**: AnalogAscention in an fpvOS release, and the integration inside fpvOS's receiver program.
5. **DVR**: full-range recordings.

## Documentation

| Document | What |
|---|---|
| [docs/README.md](docs/README.md) | index of all documentation, and a glossary |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | radio image, both sample paths, engine threads, display, recording |
| [docs/HARDWARE.md](docs/HARDWARE.md) | the AR8030 as this project uses it: taps, rates, filters, antenna switching, DMA |
| [docs/DIVERSITY.md](docs/DIVERSITY.md) | two-antenna reception: schemes, measurements, simulations |
| [docs/COLOUR.md](docs/COLOUR.md) | luma and colour decoding, picture controls |
| [docs/LATENCY.md](docs/LATENCY.md) | latency and CPU stage by stage, and the measurement log |
| [docs/FEATURES.md](docs/FEATURES.md) | every menu setting |
| [docs/INSTALL.md](docs/INSTALL.md) | installing, start-up mode, first aid |
| [docs/ROADMAP.md](docs/ROADMAP.md) | what is done, in development, and still to do |
| [CHANGELOG.md](CHANGELOG.md) | every release with its measurements |

## Building and contributing

Build on Linux or WSL with an aarch64 cross compiler:

```sh
make                 # build/analogascention: aarch64, static, without recording and playback
make MPP_INC=... MPP_LIB=...   # with recording and playback (Rockchip MPP)
make test            # the menu library: renders every screen, checks the key logic
make apptest         # display mode choice, display lock, field display
make tools           # build/rxfile: replays a recording of the radio's stream through the decoder
firmware/build.sh    # the radio image, reproduced byte for byte (firmware/README.md)
bash packaging/fpvos/desktest.sh ash    # the fpvOS scripts against a fake fpvOS
```

| Directory | What |
|---|---|
| `engine/` | the receiver: radio link, tuning, gain, search, demodulator, tracker, colour (`aa_engine.h`) |
| `app/` | the application: engine + menu + HDMI through DRM/KMS + keys + recording |
| `ui/` | the on-screen menu, a dependency-free library with its own pixel-exact test |
| `firmware/` | the analog radio images: patches against Open8030 and a reproducible build |
| `packaging/` | the Buildroot package; for fpvOS the mode switch, start-up script and installer |
| `tools/` | replay, benchmark and analysis tools for recordings of the radio's stream |
| `docs/` | documentation |

How to build, test and send changes: [CONTRIBUTING.md](CONTRIBUTING.md). Releases: [docs/RELEASING.md](docs/RELEASING.md).

## Credits and licence

AnalogAscention is free software under the **GNU General Public License v3.0 or later** ([LICENSE](LICENSE)).
Third-party parts and their licences: [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).

It stands on other people's open work:

- [Open8030](https://github.com/gehee/Open8030), the open radio firmware for the AR8030, which the analog images are
  patches of (MIT);
- [ar_libre](https://github.com/gehee/ar_libre), the open AR8030 host driver and client library; the radio link
  client here comes from it (GPL-2.0-or-later);
- [fpvOS](https://github.com/gehee/fpvOS) and [kestrel-gnd](https://github.com/gehee/kestrel-gnd), the open system
  and HD receiver it runs next to (GPL-3.0);
- [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain / MIT), and the
  [Chakra Petch](https://fonts.google.com/specimen/Chakra+Petch) font (SIL OFL 1.1).

Caddx, Ascent, Artosyn, TBS, BetaFPV, ImmersionRC and rapidFIRE are names of their owners; this project is not
affiliated with them.
