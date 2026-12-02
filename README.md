# AnalogAscention

AnalogAscention turns a digital FPV receiver built around the Artosyn AR8030 radio chip into an analog 5.8 GHz
FM video receiver. The chip has no analog receiver of its own: a small firmware image, loaded into the radio's RAM,
streams the radio's raw receive samples to the box, and everything else (FM demodulation, line and field lock,
NTSC colour, the picture on HDMI, the menu, recording) is software on the box's CPU. It runs as a mode next to the
box's normal HD mode: on [fpvOS](https://github.com/gehee/fpvOS) on a Caddx Ascent VRX Pro, switched in and out from
the menu.

Version 0.1.0-beta3, a pre-release (tested on one unit). Licence: GPL-3.0-or-later (`LICENSE`); third-party parts: `docs/THIRD_PARTY.md`.

## Status

On the one unit it was developed on (2026-11-28):

| | State |
|---|---|
| NTSC colour picture from a real camera, line-locked capture | works; signed off by eye against a reference receiver |
| Two-antenna diversity (both receive chains) | in testing: up to 0.1.0-beta3 the analog mode received on one antenna; the fix (chain B read correctly) is not yet measured on hardware |
| Auto search over all 88 channels (7.8 s), channel change (median 0.38 s to a solid lock), free frequency | works |
| Snow and a NO SIGNAL marker without a signal; no false lock in 10 minutes on an empty channel | works |
| Menu (channel panel, banner, five tabs), drawn at idle priority so that it costs the picture nothing | works |
| HDMI at 59.94 Hz for NTSC (tested at 1280x720; the size is now chosen from the screen, row below); tear-free, fields dropped only at the rate difference to the camera (2 of 11 116 in 3 min) | works ("the jumps are gone, image looks great"); the switch to 50 Hz for PAL is tested, a PAL picture is not |
| Recording and playback: H.264 in MP4, 640 x 480 at 59.94 pictures a second, hardware codec | works (needs the build with Rockchip MPP) |
| Antenna hold (SIGNAL > Antenna: A / B) | in testing, together with diversity |
| NTSC / PAL override (CHANNEL > Standard) | works |
| SYSTEM > Back to HD, `analogascention-ctl start` / `stop` | work (with an earlier version of the script; the current one is desk-tested, see below) |
| SIGNAL > Display: LOWEST DELAY | works but opt-in: lower delay, a tear line wanders through the picture |
| Refresh Sync (holds the HDMI refresh in step with the camera) | **experimental, off, not in the menu** (`AA_VSYNC_LOCK=1` turns it on for a run; `AA_VSYNC_LOCK_MENU=1` shows the menu row). In step in every mode tried on the box (2026-11-28, inside-the-box measurements), but on the one monitor it was looked at with (ASUS VG27AQ5A, which has variable refresh) it makes the picture and the menu flicker |
| Display mode chosen from the screen (native size at the camera's rate, else 1080p, else 720p), SIGNAL > Resolution / Refresh rate, changes at run time, hot-plug (also a re-plug the kernel missed) | works on the box (2026-11-28, a 1440p monitor and the capture stick): the automatic choice, all 15 modes set from the menu at run time with the 10 s confirm / revert, CPU and dropped blocks the same at 720p and 1440p; re-plugging (slow and fast swaps monitor <-> capture stick both ways, the same screen out and in, the monitor off and on) works. Not tried: a start with no screen connected. 3840x2160 shows every picture a refresh late, so the automatic choice never takes it (the menu still offers it). AUTO stops at 1080p on the VRX Pro: 2560x1440's 241.5 MHz link was unreliable on the tested monitor (2026-11-30; 1440p stays in the menu) |
| Picture settings (brightness ... negative, white balance, level colour fix, field display, Goggle look), aspect, front keys | wired; checked against synthetic colour bars (`make colourtest`), not yet on a screen; the keys only through the test hook |
| fpvOS image with the package and the menu row (fpvOS's main branch of 2026-11-28) | **booted on the box** (2026-11-28): HD menu up, RADIO > Analog Receiver listed and starting the analog mode, the picture locked; a start at boot through `S75analogascention` (Start-up: REMEMBER) once, analog picture 12.5 s after power. On the image with the fix (the published test image), by the owner: the HD link with his air unit, analog mode from the row and back with the receiver's SYSTEM > Back to HD, a few seconds each way. Not yet on this image: the row's DISARM FIRST / STOP RECORDING FIRST, the start-up mode across a power cut, the missing-image fallback, recording (`packaging/fpvos/BOX-TESTS.md` part B) |
| Started from that menu row the receiver inherited the menu's real-time scheduling (SCHED_FIFO 10): one damaged picture each second | **fixed** in this version (the receiver and `analogascention-ctl` go back to normal scheduling; the kestrel-gnd row spawns with it); checked on the box with a start as the row makes it (0 glitches in 120 s, 0 dropped fields), and by eye on the image with the fix, started from the real menu row (2026-11-28): no damaged frame |
| Current `analogascention-ctl`, start-up mode (`S75analogascention`), `install-addon.sh` | the start from the row and one start at boot on the box (above); the rest: 278 checks against a fake fpvOS |
| Radio config made on the box from fpvOS's own at each start | works on the box (the image above: the analog picture locked with the config made from its `bb_config_gnd_open8030.json`) |
| Buildroot package for fpvOS | builds (Buildroot 2025.11.3, inside fpvOS's tree), in the image above |
| PAL | untested (no PAL camera) |
| Sound | not possible (see "Limitations") |

## Hardware

| Box | State |
|---|---|
| Caddx Ascent VRX Pro (RK3568, 4 x Cortex-A55; AR8030 on internal USB), fpvOS 2026.10.beta4 and later | tested, **one unit** |
| Other AR8030 boxes | not tried; `docs/PORTING.md` says what a board needs (about three fast CPU cores, the radio's sample stream at full rate over USB) |

Several constants of the demodulator were measured on that one unit (`docs/PORTING.md`); other units of the same
model are expected to behave the same, but nobody has checked yet.

## Safety

- **The radio image only ever lives in RAM.** It is uploaded into the radio's RAM each time analog mode starts, by
  the same driver that loads the normal firmware, and is gone at the next radio start (leaving analog mode, or a
  reboot). Nothing is written to the radio's flash or the box's NAND; everything lives on the SD card.
- **HD mode is not changed.** The normal radio firmware, its config and fpvOS's program are untouched; leaving analog
  mode restarts them as at boot. The CPU governors and the interrupt affinities analog mode changes are put back.
- **Getting back to HD:** SYSTEM > Back to HD in the receiver's menu; or `analogascention-ctl stop` over ssh; or a
  reboot. If the radio does not come up with the analog image, or the receiver dies three times, the box goes back
  to HD by itself.
- **Start-up: REMEMBER** (off by default) makes a box that was switched off in analog mode start in analog mode
  again. To undo it without the menu: `analogascention-ctl stop`, or delete `/etc/analogascention.mode` on the card.
- Do not switch modes in flight: the picture is gone for the seconds the switch takes. The proposed row in fpvOS's
  menu refuses while the aircraft is armed.

## Screenshots

*To be added* (taken on the box; then this paragraph becomes the pictures): `docs/screenshots/live.png` (the live
picture with the channel banner), `channels.png` (the channel panel), `menu.png` (the menu, PICTURE tab),
`recordings.png` (DVR > Recordings), `search.png` (an auto search's result).

How they are made: the receiver's debug hooks write the picture buffer and the menu layer to files, and
`packaging/snapshot-to-png.sh` puts them together on a PC as the display does.

```sh
# on the box: analog mode started with the debug hooks on
analogascention-ctl stop; AA_DEBUG_HOOKS=1 analogascention-ctl start   # the receiver inherits the environment
echo ok > /tmp/analogascention-key                # press a key: up, down, left, right, ok, esc, rec
touch /tmp/analogascention-snap                   # -> /tmp/analogascention-snap.nv12 (the picture)
echo osddump > /tmp/analogascention-cmd           # -> /tmp/analogascention-osd.argb (the menu layer)
# on the PC (needs ffmpeg)
scp -O root@BOX:/tmp/analogascention-snap.nv12 root@BOX:/tmp/analogascention-osd.argb .   # -O: the box has no sftp
packaging/snapshot-to-png.sh analogascention-snap.nv12 analogascention-osd.argb docs/screenshots/live.png
```

Every menu screen is also rendered, without a picture, by the menu library's test (`make test`; PNGs in
`build/ui-out/`).

## Install (users, on fpvOS)

**To try it now (VRX Pro):** flash the test image of the
[v0.1.0-beta3 pre-release](https://github.com/abdukir/AnalogAscention/releases/tag/v0.1.0-beta3),
[`fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta3.img.xz`](https://github.com/abdukir/AnalogAscention/releases/download/v0.1.0-beta3/fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta3.img.xz),
as you would an fpvOS release ([fpvOS's install guide](https://github.com/gehee/fpvOS/blob/main/docs/INSTALL.md)),
boot, then RADIO > Analog Receiver. It is fpvOS at `fe52988` (a development snapshot, not an fpvOS release) with
this package and the menu row, built by this project, **not an official fpvOS build**; it goes once an fpvOS release
has the feature. Its tested state and known issues are in the release notes. Something wrong in analog mode:
SYSTEM > Diagnostic capture, then attach the `.zip` from the card to an issue.

On an fpvOS card you already run, from a release: download `analogascention-VERSION-fpvos-addon.tar.gz`, copy it to the box and
unpack it there, then:

```sh
sh install-addon.sh              # into /usr/bin, /usr/sbin, /etc/init.d, /lib/firmware; checks the radio config
analogascention-ctl start        # HD program stops, the analog image is loaded, the receiver starts
analogascention-ctl stop         # back to HD (also: SYSTEM > Back to HD, or a reboot)
sh install-addon.sh remove       # takes it all away again
```

An fpvOS image can carry AnalogAscention as a package, with a row in fpvOS's own menu: `packaging/fpvos/README.md`.

Keys in analog mode: OK opens the channel panel (all 88 channels, auto search, menu); the arrows do nothing in
live view on purpose; ESC shows the channel banner; REC starts and stops a recording. Recordings are played from
DVR > Recordings (OK plays, REC twice deletes; while playing OK pauses, LEFT / RIGHT go 10 s, UP / DOWN 60 s, ESC
stops).

## Build (developers)

On Linux (or WSL) with a cross compiler for aarch64 (Debian / Ubuntu: `gcc-aarch64-linux-gnu`) and a native gcc:

```sh
make                 # build/analogascention: aarch64, statically linked, without recording and playback
make MPP_INC=... MPP_LIB=...   # with recording and playback (Rockchip MPP; linked dynamically)
make tools           # build/rxfile: replays a raw stream recording through the demodulator on the PC
make test            # the menu library's test: renders every screen, checks the key logic
make apptest         # the display mode choice and the display lock, against mode lists and a model of the display
firmware/build.sh    # the radio image -> firmware/analogascention.img, byte for byte (firmware/README.md)
bash packaging/fpvos/desktest.sh ash    # the fpvOS scripts against a fake fpvOS
```

The radio image's SHA-256 is `85d221dc28dfba7cbc62aa150d77573420c3ddf8489d43b3dd069302052f200d`
(`firmware/analogascention.img.sha256`). More in `CONTRIBUTING.md`; how a release is made: `docs/RELEASING.md`.

## Latency

Measured **inside the box**: from the moment the radio sampled the last part of a picture line to the moment the
display controller sends that line out of the HDMI port, from the receiver's own time stamps and the display's
vblank times (`docs/LATENCY.md`), with the build of 2026-11-26 (1280x720 at 59.94 Hz, the previous display lock).
The camera's delay before it and the screen's after it come on top; a glass-to-glass measurement has not been made
yet. Refresh Sync, which gives the two lower figures below, is experimental and off by default (see Status).

| Display (SIGNAL > Display, Refresh Sync) | Capture to HDMI out, with a camera |
|---|---|
| TEAR-FREE (default), Refresh Sync off | 19 .. 36 ms, the phase walking slowly between the camera and the display |
| TEAR-FREE, Refresh Sync on | 21.7 ms |
| LOWEST DELAY, Refresh Sync off | about 10 ms on average (measured on the snow); a tear line wanders through the picture |
| LOWEST DELAY, Refresh Sync on | 4.4 ms mean (p50 4.1 ms), tears in about 0.3 % of refreshes |

The receiver's own processing is about 2 ms of that; the rest is waiting for the display.

## Limitations

- **No sound.** The transmitter's sound subcarrier (6.0 / 6.5 MHz) is not in the sample stream the radio image
  can read (about 8.3 million reads a second); it would need a faster read loop on the radio. HDMI carries digital
  silence, so that screens and capture devices get a defined sound track.
- **PAL untested**, recording included.
- **One unit tested.** Needs about three fast CPU cores: a box with a weaker host (the regular Ascent VRX, for
  example) is expected to be too slow.
- Refresh Sync flickers on the one monitor it was looked at with (experimental, off); the front keys have not yet
  been pressed by hand.

## What is in here

| Directory | What |
|---|---|
| `engine/` | The receiver: radio link, tuning, gain, search, the demodulator and its threads, behind one header (`aa_engine.h`). |
| `ui/` | The on-screen menu as a library with no dependencies; its own test. |
| `app/` | The reference application: engine + menu + HDMI through DRM/KMS + keys + recording + HDMI sound (silence). |
| `firmware/` | The analog radio image: one patch against Open8030 at a pinned commit, and a build script that reproduces it. |
| `packaging/` | The Buildroot package; for fpvOS: the mode switch, the start-up script, the installer, the kestrel-gnd and fpvOS changes. |
| `docs/` | Architecture, latency, integration into other systems, porting, releasing, third-party parts. |

## Acknowledgements

AnalogAscention stands on other people's open work:

- [Open8030](https://github.com/gehee/Open8030), the open radio firmware for the AR8030, which the analog image is
  a patch of (MIT);
- [ar_libre](https://github.com/gehee/ar_libre), the open AR8030 host driver and client library; the radio link
  client here comes from it (GPL-2.0-or-later);
- [fpvOS](https://github.com/gehee/fpvOS) and [kestrel-gnd](https://github.com/gehee/kestrel-gnd), the open system
  and HD receiver it runs next to (GPL-3.0);
- [stb_truetype](https://github.com/nothings/stb) by Sean Barrett (public domain / MIT), and the
  [Chakra Petch](https://fonts.google.com/specimen/Chakra+Petch) font (SIL OFL 1.1).
