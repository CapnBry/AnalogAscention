# RADIO > Analog Receiver: AnalogAscention's analog 5.8 GHz receiver, when it is installed

*Text for the kestrel-gnd pull request (https://github.com/gehee/kestrel-gnd). The commit is
`kestrel-gnd-analog-receiver-row.patch` (`git format-patch`, against kestrel-gnd `73df162`, the commit fpvOS pins on
2026-11-28). Everything after the line is the pull request's text.*

---

Hello! This adds one action row to the RADIO tab, **Analog Receiver**, for
[AnalogAscention](https://github.com/abdukir/AnalogAscention): an optional fpvOS package (its fpvOS pull request
follows this one) that turns the VRX Pro into an analog 5.8 GHz receiver, with its own picture and menu, by loading
an analog image into the radio's RAM. The row is how a pilot gets there from kestrel-gnd; the receiver's own menu
has Back to HD.

## What it does

- The row comes right after **VRX Radio Firmware**, linked or not, and only when
  `/usr/sbin/analogascention-ctl` is installed (checked once per start: the package installs it with the image).
  Without the package the menu is exactly as before.
- It is an action row (type 3, like Bind and DVR > Format): Enter runs
  `setsid /usr/sbin/analogascention-ctl start </dev/null >/dev/null 2>&1 &` through `run_shell` (no descriptors,
  no signal blocked) and does **not** wait. The script stops kestrel-gnd itself (`S70kestrel stop`): waiting for it
  under `osd_mutex` would hold up the SIGINT until the kill -9, and the script has to outlive this process.
- Like DVR > Format it refuses while armed ("DISARM FIRST") and while recording ("STOP RECORDING FIRST"); otherwise
  the row's status reads STARTING until kestrel-gnd is stopped. The script brings kestrel-gnd back
  (`S70kestrel start`) when the pilot leaves analog mode.
- The spawn runs with ordinary scheduling: `analog_enter()` is called on the key thread, which is SCHED_FIFO 10,
  and `posix_spawn` hands the calling thread's policy to the child. Left as it was, the shell, the script, the
  radio bring-up and AnalogAscention's receiver all ran SCHED_FIFO 10; the receiver's demodulator threads then ran
  into the kernel's real-time limit and stalled once a second (seen on the box: `sched: RT throttling activated`,
  a damaged picture each second). As `DvrRecorder`'s `OrdinaryScheduling` does for a recording, the thread goes to
  SCHED_OTHER for the `run_shell` call and back right after it (`run_shell` returns at once: the script is
  detached). `run_shell` itself is not changed, so its other callers behave as before.
- Item id 18 (17 is Link Profile).

56 lines in `hud/osd.hpp`, `hud/osd_detail.hpp`, `hud/osd_keys.cpp`, `hud/osd_menu_rows.cpp`. The native menu
(`hud/lvgl`) is not changed: the native receivers have no AR8030 USB radio for AnalogAscention to use.

## How it was tested

- Applies to `73df162`; both changed files compile on a PC (`g++ -std=c++17 -fsyntax-only -Wall`, no warning from
  the new lines), and kestrel-gnd builds with it for the VRX Pro inside a complete fpvOS image (Buildroot 2025.11.3).
- On the box (one VRX Pro, 2026-11-28): with an image without the scheduling change the row was listed in RADIO
  and Enter switched to the analog receiver, and that is where the inherited SCHED_FIFO 10 showed. An image with
  this commit was then flashed and booted on the same box: Enter on the row started the analog receiver with a
  clean picture (no stall). On that image the HD link with an air unit works, and the way back works too: the
  receiver's SYSTEM > Back to HD brings kestrel-gnd back (a few seconds each way).
- Not yet tried: DISARM FIRST and STOP RECORDING FIRST (AnalogAscention's `packaging/fpvos/BOX-TESTS.md` B4, B5);
  I will report them here.

An observation you may want for your own shell-outs: `run_shell` hands the calling thread's scheduling to the child,
so whatever it starts from a real-time thread runs SCHED_FIFO (`posix_spawnattr` with `POSIX_SPAWN_SETSCHEDULER`
would set it per call). For example `Ar8030Link::restart_with` runs `S70kestrel stop; S60ar8030 restart; ...;
S70kestrel start` through it, and a kestrel-gnd started that way would begin with its caller's policy; I have not
checked which thread calls it there.

## Questions

1. Placement: right after VRX Radio Firmware (and so before Link Profile when linked). Elsewhere better?
2. If `analogascention-ctl start` refuses before it touches HD (a file missing), kestrel-gnd keeps running and the
   row stays on STARTING; the reason is in AnalogAscention's log. Should the row show it instead (the script has
   `analogascention-ctl config` for a check that prints one line)?
