# AnalogAscention

**An analog 5.8 GHz FPV receiver for the Caddx Ascent VRX Pro: the digital HD ground station also receives analog
video, shown on HDMI.**

`version 0.1.0-beta4 (pre-release)` · `hardware: Caddx Ascent VRX Pro` · `runs on: fpvOS` · `licence: GPL-3.0-or-later` · `status: public beta`

<p align="center">
  <img src="docs/images/live-colour.jpg" width="480"
       alt="A live analog NTSC picture with a flight controller's OSD, received by AnalogAscention and captured from the box's HDMI output">
  <br>
  <sub>A live analog NTSC picture with the flight controller's OSD, as it leaves the box's HDMI port (HDMI capture card,
  strong signal; cropped).</sub>
</p>

The VRX Pro is a digital ground unit built around the Artosyn AR8030 radio chip. That chip has no analog receiver of
its own. AnalogAscention loads a small firmware image into the radio's RAM that streams the radio's raw receive
samples to the box. Everything else is software on the box's processor: FM demodulation, line and field lock, NTSC
and PAL colour, the picture on HDMI, the menu and recording. It runs as a second mode next to the box's normal HD
mode, on [fpvOS](https://github.com/gehee/fpvOS), switched in and out from the menu.

- [What it is, and what it is not](#what-it-is-and-what-it-is-not)
- [Supported hardware](#supported-hardware)
- [Features](#features)
- [How it compares to a standard analog VRX](#how-it-compares-to-a-standard-analog-vrx)
- [Install](#install)
- [Testing and reporting](#testing-and-reporting)
- [Safety and limits](#safety-and-limits)
- [Roadmap](#roadmap)
- [FAQ](#faq)
- [For developers](#for-developers)
- [Credits and licence](#credits-and-licence)

## What it is, and what it is not

**It is:**

- a complete analog 5.8 GHz video receiver mode for a box you may already own: 88 channels plus any frequency,
  auto search, two-antenna diversity, picture controls, an on-screen menu and a DVR with playback;
- HDMI output to any monitor, TV, HDMI goggles or capture device, at the screen's own resolution;
- open source (GPL-3.0), loaded from the SD card, removable at any time.

**It is not:**

- a way to receive analog and HD at the same time: the box has one radio, so it is one mode or the other;
- a transmitter or an analog-to-digital link: analog mode only receives;
- an audio receiver: analog mode has no sound ([limits](#safety-and-limits));
- part of an fpvOS release yet: it is merged into fpvOS's development branch, and until a release carries it, this
  project publishes a test image;
- tested on many units: it was developed on one VRX Pro, and a few testers run it.

## Supported hardware

| Box | State |
|---|---|
| Caddx Ascent VRX Pro (RK3568, 4 x Cortex-A55; AR8030 on internal USB), fpvOS 2026.10.beta4 and later | supported; developed and measured on one unit, run by a few testers |
| Caddx Ascent VRX (regular) | not expected to work: about three fast CPU cores are needed, and it has fewer |
| Other AR8030 boxes | not tried; [docs/PORTING.md](docs/PORTING.md) says what a board needs |

| Around it | Tested with |
|---|---|
| Screens | an HDMI monitor (1440p, also driven at 1080p and 720p), a USB HDMI capture stick |
| Cameras and transmitters | NTSC and PAL analog FPV cameras; a TBS Unify Pro32 Nano VTX; BetaFPV Air / C03 cameras on BetaFPV flight controllers (a tester) |

## Features

Items marked **new** came with 0.1.0-beta4 (they were not in 0.1.0-beta3). The
full list of menu settings with their defaults is in **[docs/FEATURES.md](docs/FEATURES.md)**.

### Picture

- **NTSC and PAL colour**, decoded by the TV standard: black, white and colour from every line's own sync and colour
  burst, no numbers tuned to one camera. NTSC is the most tested; PAL lock and colour were checked with a real PAL
  camera on the HDMI capture (**new**).
- **Picture controls** in the decoder itself, so they add no delay and recordings get them too: brightness,
  contrast, saturation, hue, gamma, black and white level, highlights roll-off, white balance (colour temperature
  and tint), sharpness, noise reduction, colour on/off; three preset slots; a **Goggle look** preset measured
  against an ImmersionRC rapidFIRE and an RX5808 EVO (the wider ranges, white balance and Goggle look are **new**).
- **Aspect** 4:3 (pillarbox), 16:9 (stretch) or ZOOM; mirror, flip, negative.
- **Field display STEADY** (**new**): picture and OSD lettering stand still, with no added delay.
- The flight controller's OSD lettering is decoded cleanly, including transmitters with a small FM deviation
  (BetaFPV Air / C03; fixed in 0.1.0-beta3, confirmed by a tester).

### Reception

- **Two-antenna diversity** (**new**): the box has two receive chains; the radio compares both antennas in every
  line's pause and takes the picture from the stronger one (selection diversity: the two signals are not
  combined). Measured on the box (2026-12-03, NTSC, a shadow moved over the antennas by hand): fields locked
  **88.6 %** with diversity per line, 73.7 % per frame, 20.5 % on one antenna. Up to and including 0.1.0-beta3 the
  analog mode received on one antenna only.
- **Narrow filter** (**new**, AUTO by default): at the edge of range the radio's filter can be cut to about half
  its width, about 3 dB less noise. A softer picture with pale colour, but one that holds where the wide filter gives
  snow. AUTO goes narrow within about 50 ms of the wide picture failing and back to wide for colour as soon as the
  level allows; the radio takes the change 10 - 25 ms after the decision (measured on the box). Measured at the range edge (VTX in pit mode, C/N 7 to 9 dB, still scene, HDMI
  capture): temporal noise 12.2 narrow against 28 to 56 wide, 0 lock losses in 58 s against 29 and more.
- **Weak-signal decoder** (**new**, always on): robust levels, click repair and low-signal sync, each active only
  below its signal threshold, so a strong picture is unchanged. In an offline benchmark (real recordings with added noise):
  +0.4 to +6.1 dB picture quality (luma PSNR) at 10 to 4 dB C/N, lock held down to 4 dB instead of 6.
- **Fast sync and fade flywheel** (**new**): through a short drop-out (a hand over the antennas, the quad turning)
  the receiver keeps line, field and colour timing running instead of locking onto the noise. On the box, after
  drop-outs of 0.3 to 3 s, the picture was back in the first captured frame, in place and in colour (before: 100 to
  650 ms of grey, torn or rolling frames). Offline: cold start to a right picture 79 to 136 ms, a transmitter
  switched on 67 to 113 ms.
- **No false picture on an empty channel**: black-and-white static and a NO SIGNAL marker; 0 seconds of false lock
  in 10 minutes per filter mode on the box (**new**; 0.1.0-beta3 was also checked for 10 minutes on an empty
  channel).
- Automatic gain, automatic fine tuning (±3 MHz, or by hand), automatic NTSC / PAL detection.

<p align="center">
  <img src="docs/images/range-edge-wide-narrow.jpg" width="720"
       alt="The same scene at the range edge: wide filter on the left, narrow filter on the right">
  <br>
  <sub>The same still scene at the edge of range (VTX in pit mode, C/N 7 to 9 dB), HDMI capture. Left: wide filter,
  colour noise everywhere. Right: narrow filter, a usable black-and-white picture.</sub>
</p>

### Latency

Measured **inside the box**: from the moment the radio sampled a picture line to the moment the display controller
sends that line out of the HDMI port, from the receiver's own time stamps (2026-11-26, 1280x720 at 59.94 Hz;
[docs/LATENCY.md](docs/LATENCY.md)). The camera before it and the screen after it come on top. A glass-to-glass
measurement has not been made yet.

| SIGNAL > Display | Capture to HDMI out |
|---|---|
| TEAR-FREE, Refresh Sync OFF | 19 to 36 ms, depending on the phase between camera and screen, which drifts slowly |
| LOWEST DELAY, Refresh Sync OFF | about 10 ms on average; a tear line wanders through the picture |
| TEAR-FREE with Refresh Sync (default since 2026-12-05) | 21.7 ms (1080p59.94, DMA wide 2026-12-05: about 21-23 ms) |
| LOWEST DELAY with Refresh Sync | 4.4 ms mean, tears in about 0.3 % of refreshes |

The receiver's own processing is about 2 ms of it; the rest is waiting for the display. Refresh Sync holds the
screen's refresh in step with the camera, a few ms after each field is ready (without it a field can wait up to a
whole refresh: 15.6 ms on 2026-12-05). It made one variable-refresh monitor flicker (2026-11-28): if your screen
flickers or blanks, turn SIGNAL > Display > Refresh Sync OFF.

### On-screen menu and OSD

- Seven front keys: OK opens the channel panel, REC records, ESC shows the channel banner. **The arrows do nothing
  in live view**, so a bumped key never changes the channel in flight.
- Channel panel with all 88 channels in a grid, AUTO SEARCH, a frequency editor and the menu.
- Menu with five tabs (CHANNEL, PICTURE, SIGNAL, DVR, SYSTEM) and a help line under every row; drawn at idle
  priority so that it costs the picture nothing.
- Channel banner with band, channel, frequency and signal (bars and C/N in dB); NO SIGNAL marker; Signal details
  page (level, lock, use of each antenna, drops).
- HDMI mode chosen from the screen (its native size at the camera's rate, else 1080p, else 720p), 59.94 Hz for
  NTSC and 50 Hz for PAL; resolution and refresh rate can be changed at run time with a 10 s confirm; hot-plug.

<p align="center">
  <img src="docs/images/ui-channels.png" width="333" alt="The channel panel: 11 bands of 8 channels">
  &nbsp;
  <img src="docs/images/ui-menu-picture.png" width="245" alt="The menu, PICTURE tab, editing Aspect">
  <br>
  <sub>The channel panel and the PICTURE tab, rendered by the menu library's test (<code>make test</code>): the same
  drawing code as on the box, with a test picture behind.</sub>
</p>

### DVR

- REC records the picture as H.264 in MP4 (640 x 480, 59.94 pictures a second for NTSC, 50 for PAL) with the
  box's hardware encoder, at 4, 6 or 8 Mbit/s, to the SD card.
- Recordings can be played on the box (pause, 10 s and 60 s seeks) and deleted from the menu.
- Pause on signal loss or keep recording the static; an optional REC mark with the time.
- A reception log (`.csv`, one line per field: lock, C/N, both antennas) next to each recording (**new**).

### Band scan and channels

- 88 channels in 11 bands (A, B, E, F, R, L, D, U, O, H, X) and any frequency from 4900 to 6000 MHz in 1 MHz steps.
- **Auto search** over all 88 channels in 7.8 s (measured on the box), or over the 48 common ones. It lists only
  channels where a video picture locks, so Wi-Fi and digital links are left out, with the signal of every channel
  as bars and the standard of each find.
- Channel change: the picture back 79 and 110 ms after the retune (two hops on the box, **new**).

<p align="center">
  <img src="docs/images/ui-search.png" width="640" alt="The auto search result screen">
  <br>
  <sub>The auto search result, rendered by the menu library's test with sample data.</sub>
</p>

### Switching between HD and analog

- fpvOS's menu > RADIO > Analog Receiver starts analog mode; the receiver's SYSTEM > Back to HD returns.
- The switch reloads the radio firmware: about 15 to 20 s from HD to the analog picture (14 s measured on
  2026-12-04).
- SYSTEM > Start-up REMEMBER makes the box start in the mode it was switched off in.
- If anything goes wrong on the way (a missing file, a radio that does not come up, a receiver that stops three
  times), the box goes back to HD by itself.

<p align="center">
  <img src="docs/images/no-signal.jpg" width="480" alt="The NO SIGNAL screen over black-and-white static">
  <br>
  <sub>No transmitter: black-and-white static, the NO SIGNAL marker with the time since the picture was lost, and the
  signal bar (HDMI capture).</sub>
</p>

## How it compares to a standard analog VRX

"Standard analog VRX" here means a typical receiver module of the RX5808 class, or a goggle receiver module with
diversity. Those vary; the left column describes what is common, not one product. Numbers in the right column are
**measured** where marked, with the conditions given. Nothing here was measured head-to-head against another
receiver, except the colour look.

| | Typical analog VRX | AnalogAscention on the VRX Pro |
|---|---|---|
| How it receives | an FM video demodulator chip; composite video out | the AR8030 radio's raw samples, demodulated in software on the box's processor |
| Video output | composite (analog), straight into goggles or a screen | **HDMI**, up to 1080p (AUTO) at the camera's rate; any HDMI screen, goggles with HDMI in, capture devices |
| Receiver latency | **practically none**: composite passes straight through; the screen adds its own | **measured** inside the box, capture to HDMI out: about 21 to 23 ms tear-free with Refresh Sync (default; 19 to 36 ms without), 4 to 10 ms lowest delay; the screen adds its own. **The standard VRX is better here.** |
| Time to a picture | **seconds from power-on** | 14 s from HD to the analog picture (**measured**; radio firmware reload); about 12 to 13 s from power-on with Start-up REMEMBER (**measured once**). **The standard VRX is better here.** |
| Back after a drop-out | the screen re-syncs on its own as the signal returns | picture back in the first frame after a 0.3 to 3 s drop-out, in place and in colour (**measured** on the box, HDMI capture at 60 fps) |
| Channel change | near-instant tuning | picture 79 and 110 ms after the retune (**measured**, two hops on the box) |
| Channels | 40 to 48 on most (A, B, E, F, R, often L); more on some modules | **88** in 11 bands, plus any frequency 4900 to 6000 MHz in 1 MHz steps |
| Band scan | RSSI per channel on many | auto search of 88 channels in 7.8 s (**measured**) that lists only channels with a real video picture; signal bars for every channel |
| Diversity | two receivers, switched between them on many goggle modules | two receive chains, selection per video line; fields locked under a moving shadow 88.6 % against 20.5 % on one antenna (**measured** on the box) |
| Weak signal | depends on the module; some add their own processing | narrow filter (about 3 dB less noise), weak-signal decoder, fade flywheel. **Range against a standard VRX not measured yet.** |
| Signal readout | RSSI | carrier to noise in dB for each antenna chain, bars, Signal details |
| Sound | **yes**, the audio subcarrier | **no**: the radio's sample stream cannot carry it. **The standard VRX is better here.** |
| Picture adjustment | a few controls on goggles; none on bare modules | full set in the decoder (brightness to white balance), presets, a Goggle look measured against a rapidFIRE and an RX5808 EVO |
| On-screen menu | goggles: yes; modules: buttons and LEDs | full menu with help lines, driven by the box's front keys |
| DVR | on goggles, in many formats; an external DVR for modules | H.264 MP4 with playback on the box, reception log per recording |
| NTSC / PAL | passed through | decoded; NTSC the most tested |
| HD digital | no | the same box keeps its HD digital mode, one menu row away |
| Updates | fixed firmware, or vendor updates | open source; a new version is a new SD card image or add-on |
| Form factor | small module, low power, inside goggles | a ground station box that needs an HDMI screen |

## Install

Short version, for the test image (details and the other ways in **[docs/INSTALL.md](docs/INSTALL.md)**):

1. Download the test image from [Releases](https://github.com/abdukir/AnalogAscention/releases)
   (for 0.1.0-beta4: [`fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta4.img.xz`](https://github.com/abdukir/AnalogAscention/releases/download/v0.1.0-beta4/fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta4.img.xz)).
2. Flash it to a microSD card as you would an fpvOS release
   ([fpvOS's install guide](https://github.com/gehee/fpvOS/blob/main/docs/INSTALL.md)), and boot.
3. fpvOS's menu > RADIO > Analog Receiver. Back to HD: the receiver's SYSTEM > Back to HD.

On an fpvOS card you already use, the add-on (`analogascention-<version>-fpvos-addon.tar.gz`) adds four files with
`install-addon.sh`. People who build fpvOS can enable the Buildroot package.

**In fpvOS:** the package and the RADIO > Analog Receiver row were merged into fpvOS's `next` branch on 2026-11-28
(gehee/fpvOS#19, gehee/kestrel-gnd#16). An fpvOS release with it will replace the test image. A deeper
integration, with the analog mode inside fpvOS's own program kestrel-gnd, is under review (gehee/kestrel-gnd#21).

## Testing and reporting

Test images are the pre-releases on the [Releases](https://github.com/abdukir/AnalogAscention/releases) page.
**[docs/TESTING.md](docs/TESTING.md)** has a short checklist and the list of what to send.

When something looks wrong: **SYSTEM > Diagnostic capture** with the problem on screen, then attach the `.zip` it
saves to an [issue](https://github.com/abdukir/AnalogAscention/issues/new/choose). The receiver's log is
`/var/log/analogascention.log`.

## Safety and limits

**Safety**

- **The radio image only ever lives in RAM.** It is uploaded into the radio's RAM each time analog mode starts, and
  is gone at the next radio start (leaving analog mode, or a reboot). Nothing is written to the radio's flash or the
  box's internal memory; everything lives on the SD card.
- **Receive only.** Analog mode never transmits.
- **HD mode is not changed.** The normal radio firmware, its config and fpvOS's program are untouched; leaving
  analog mode restarts them as at boot. The CPU and interrupt settings analog mode changes are put back.
- **Getting back to HD:** SYSTEM > Back to HD (OK twice); or `analogascention-ctl stop` over ssh; or a power cycle
  (unless Start-up is REMEMBER). If the radio does not come up with the analog image, or the receiver stops three
  times, the box goes back to HD by itself. To undo Start-up REMEMBER without the menu: `analogascention-ctl stop`,
  or delete `/etc/analogascention.mode` on the card.
- **Do not switch modes in flight**: the picture is gone for the seconds the switch takes. The fpvOS menu row
  refuses while the aircraft is armed.

**Limits**

- **No sound.** The transmitter's sound subcarrier (6.0 / 6.5 MHz) is outside the sample stream the radio can
  deliver. HDMI carries digital silence, so screens and capture devices get a defined sound track.
- **Latency** is higher than a plain analog receiver's (see above): the HDMI chain waits for the display.
- **Switching takes seconds**, not an instant.
- **One unit measured.** Several constants were measured on the development unit; other units are expected to
  behave the same.
- **Known issues in 0.1.0-beta4:** DVR recordings are clamped to video levels (16 to 235) while tagged full range,
  so players show crushed blacks and clipped whites; a few dots at the picture's left edge with Diversity PER LINE;
  SIGNAL > Sample path DMA (experimental) gives a grainier black-and-white picture than the standard path; one slow
  Back to HD was seen once, on the 0.1.0-beta3 test card. Fixed since 0.1.0-beta3: reception on one antenna only,
  PAL lock losses.
- The narrow filter can leave dark patches on bright OSD lettering with some transmitters (a limit of the radio's
  filter width).

## Roadmap

Open work, roughly in order. None of it is promised by a date.

- Testers' results with 0.1.0-beta4 (range, the narrow filter AUTO's switching, diversity), and the defaults tuned
  from them.
- AnalogAscention in an fpvOS release; the integration inside kestrel-gnd (gehee/kestrel-gnd#21).
- Field range tests against standard receivers, and a glass-to-glass latency measurement.
- DVR: full-range recordings.
- Refresh Sync (lower, steady latency; on by default) checked on more monitors.
- The DMA sample path (an experimental way of reading the radio) made fast enough for the box.
- Reports from more units and other AR8030 boxes.

## FAQ

**Does it change anything on my box?** It adds files to the SD card. The radio image is loaded into RAM only;
nothing is flashed. Put your old card back and the box is as before.

**Can I use it with my goggles?** With goggles that have an HDMI input, yes, like any HDMI screen. Analog goggles
with only a composite input would need an HDMI-to-composite converter, which adds its own delay.

**Is it as good as my goggle module?** Picture and colour were compared with two analog receivers on a recording;
range and latency have not been compared head to head. If you can compare, please report
([docs/TESTING.md](docs/TESTING.md)).

**Why no sound?** The radio delivers about 8.3 million samples a second; the sound subcarrier at 6.0 / 6.5 MHz
would need a faster read loop on the radio.

**Why does switching take 15 seconds?** The radio's firmware is reloaded each way: the analog image on the way in,
the normal HD firmware on the way out.

**Does it work on the regular Ascent VRX?** It is not expected to: the receiver needs about three fast CPU cores.

**Does it work with PAL cameras?** Yes. NTSC is the most tested; PAL lock and colour were checked with a real PAL
camera for 0.1.0-beta4.

**What happens if analog mode crashes?** The box goes back to HD by itself.

## For developers

Build on Linux (or WSL) with an aarch64 cross compiler:

```sh
make                 # build/analogascention: aarch64, static, without recording and playback
make MPP_INC=... MPP_LIB=...   # with recording and playback (Rockchip MPP)
make test            # the menu library's test: renders every screen, checks the key logic
make apptest         # display mode choice and display lock
firmware/build.sh    # the radio image, byte for byte (firmware/README.md)
bash packaging/fpvos/desktest.sh ash    # the fpvOS scripts against a fake fpvOS
```

| Document | What |
|---|---|
| [CONTRIBUTING.md](CONTRIBUTING.md) | building, testing, the replay tool, how to send changes |
| [CHANGELOG.md](CHANGELOG.md) | every version, and the unreleased changes with their measurements |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | how it is put together: radio image, engine threads, display |
| [docs/LATENCY.md](docs/LATENCY.md) | latency and CPU, stage by stage |
| [docs/COLOUR.md](docs/COLOUR.md) | the picture and colour decode, the picture controls |
| [docs/INTEGRATION.md](docs/INTEGRATION.md) | adding it to another system |
| [docs/PORTING.md](docs/PORTING.md) | bringing up another board |
| [docs/RELEASING.md](docs/RELEASING.md) | how a release is made |
| [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md) | third-party parts and their licences |
| [firmware/README.md](firmware/README.md) | the analog radio image, its patch and checksum |
| [packaging/fpvos/README.md](packaging/fpvos/README.md) | the fpvOS package, mode switch, start-up script and installer |
| [packaging/fpvos/BOX-TESTS.md](packaging/fpvos/BOX-TESTS.md) | the on-box tests of the package and the menu row |
| [packaging/snapshot-to-png.sh](packaging/snapshot-to-png.sh) | screenshots from the box: the picture buffer and the menu layer (written by the receiver's debug hooks with `AA_DEBUG_HOOKS=1`) put together on a PC |

| Directory | What |
|---|---|
| `engine/` | the receiver: radio link, tuning, gain, search, the demodulator and its threads (`aa_engine.h`) |
| `ui/` | the on-screen menu, a library with no dependencies, with its own test |
| `app/` | the application: engine + menu + HDMI through DRM/KMS + keys + recording |
| `firmware/` | the analog radio image: one patch against Open8030 and a build script that reproduces it |
| `packaging/` | the Buildroot package; for fpvOS the mode switch, start-up script and installer |
| `tools/` | replay and benchmark tools for recordings of the radio's stream |
| `docs/` | user and developer documentation |

## Credits and licence

AnalogAscention is free software under the **GNU General Public License v3.0 or later** ([LICENSE](LICENSE)).
Third-party parts and their licences: [docs/THIRD_PARTY.md](docs/THIRD_PARTY.md).

It stands on other people's open work:

- [Open8030](https://github.com/gehee/Open8030), the open radio firmware for the AR8030, which the analog image is a
  patch of (MIT);
- [ar_libre](https://github.com/gehee/ar_libre), the open AR8030 host driver and client library; the radio link
  client here comes from it (GPL-2.0-or-later);
- [fpvOS](https://github.com/gehee/fpvOS) and [kestrel-gnd](https://github.com/gehee/kestrel-gnd), the open system
  and HD receiver it runs next to (GPL-3.0);
- [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain / MIT), and the
  [Chakra Petch](https://fonts.google.com/specimen/Chakra+Petch) font (SIL OFL 1.1).

Caddx, Ascent, Artosyn, ImmersionRC and rapidFIRE are names of their owners; this project is not affiliated with them.
