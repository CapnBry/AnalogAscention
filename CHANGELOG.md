# Changelog

## 0.1.0-beta1 (2026-11-28, pre-release)

A first pre-release, tested on one Caddx Ascent VRX Pro. What ran on that box and what did not: "Status" in
`README.md`.

The first version as a project of its own, split out of the research tree it was developed in.

- Receiver (`engine/`): the AR8030's sample tap streamed by an analog radio image, FM demodulation on three worker
  threads (NEON; about 60 % of a core each), horizontal and vertical lock, NTSC colour, antenna diversity, line-locked capture, gain control, auto
  search over 88 channels and free frequencies, retuning without reloading the radio, black-and-white snow and a
  NO SIGNAL marker without a signal. PAL is decoded but untested.
- Menu (`ui/`): a library with no dependencies (channel panel, banner, five tabs, settings file, themes), with its
  own test that renders every screen.
- Reference application (`app/`): HDMI output through two DRM planes at 59.94 Hz for NTSC (50 Hz for PAL), three
  picture buffers committed before each vblank (no bursts of dropped or repeated fields), SIGNAL > Display LOWEST
  DELAY, Refresh Sync (the display held in step with the camera; experimental, see below), front keys, recording and
  playback (H.264 in fragmented MP4 through Rockchip MPP and RGA, optional at build time), digital silence on the
  HDMI sound output.
- Radio image (`firmware/`): one patch against Open8030 `61f4dc7`; `build.sh` builds it from a fresh clone, Open8030's
  pinned toolchain included, to the same bytes as the tested image (SHA-256 `04095dd7...`; with the antenna hold
  below, `bec5f9a9...`).
- Display mode (`app/`): chosen from the screen's own list (native size at the camera's rate, else 1080p, else 720p)
  instead of a fixed 1280x720; SIGNAL > Resolution / Refresh rate; changed at run time without restarting the
  receiver; hot-plug (kernel events, and the screen's identity over DDC for a re-plug the kernel missed, with a
  re-detect through sysfs); the menu buffer at most 1920x1080, scaled up by its plane; zoom cropped for the screen's
  shape. The display lock works in any mode (it could hold itself at a wrong camera period and never get in step: seen
  at 1440p), at 120 Hz in flip mode too, logs and lets go when it cannot pull in (experimental: see below). Tested on the
  box on 2026-11-28 with a 1440p monitor and the capture stick (all modes, re-plugging); a start with no screen was
  not tried.
- Antenna: SIGNAL > Antenna holds chain A or B (or AUTO, diversity) without restarting the stream; the radio image
  says in its frames that it can (feature level 1), and the row is hidden with an image that cannot.
- Quiet by default: the status line and the demodulator's debug messages only with `-v` / `AA_VERBOSE=1`; lock
  acquired / lost is always reported. The test hooks are now `/tmp/analogascention-*` and only active with
  `AA_DEBUG_HOOKS=1`.
- fpvOS (`packaging/fpvos/`): `analogascention-ctl` switches between HD and analog and back (detached from its
  caller, with a fallback to HD when the radio or the receiver fails; the radio config made on the box from the
  box's own, so that no vendor data is shipped); `S75analogascention`, the start-up mode;
  `install-addon.sh`; a patch for kestrel-gnd that adds RADIO > Analog Receiver; `desktest.sh`, a PC test of the
  scripts.
- Buildroot package (`packaging/buildroot/analogascention/`), downloading the release's source and radio image,
  built with Buildroot 2025.11.3 inside fpvOS's tree; the fpvOS pull request's branch (`fpvos-pr.sh`) and its text,
  the kestrel-gnd pull request's commit and text, the box tests for both (`packaging/fpvos/BOX-TESTS.md`).
- CI (`build`: tests, static and DVR cross builds) and a release workflow that makes a draft release (off until
  turned on); `docs/RELEASING.md`.

- Refresh Sync is experimental: off by default and not in the menu (`AA_VSYNC_LOCK_MENU=1` shows the row,
  `AA_VSYNC_LOCK=1` turns it on for a run), as it makes the picture and the menu flicker on the one monitor it was
  looked at with (ASUS VG27AQ5A).
- Fixed before release (found when the fpvOS image with the package was first booted, 2026-11-28): started from
  kestrel-gnd's menu row the receiver inherited the menu's key thread's real-time scheduling (SCHED_FIFO 10,
  handed on by `posix_spawn`), its demodulator threads ran into the kernel's real-time limit, and the picture was
  damaged once a second (3 % of the fields dropped). The receiver now starts in the normal class, nice 0, on all
  cores (one log line when it had to change that); `analogascention-ctl` does the same for itself and so for the
  radio bring-up, the supervisor and kestrel-gnd when it restarts it (with `chrt` / `taskset` where they exist);
  the kestrel-gnd row spawns the script with ordinary scheduling.

Known gaps: see "Status" and "Limitations" in `README.md`. Tested on one Ascent VRX Pro.
