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
- Item id 18 (17 is Link Profile).

39 lines in `hud/osd.hpp`, `hud/osd_detail.hpp`, `hud/osd_keys.cpp`, `hud/osd_menu_rows.cpp`. The native menu
(`hud/lvgl`) is not changed: the native receivers have no AR8030 USB radio for AnalogAscention to use.

## How it was tested

- Applies to `73df162`; both changed files compile on a PC (`g++ -std=c++17 -fsyntax-only -Wall`, no warning from
  the new lines), and kestrel-gnd builds with it for the VRX Pro inside a complete fpvOS image (Buildroot 2025.11.3;
  the row's strings are in the binary).
- **Not yet seen on a screen**: that image has not been booted yet. The test steps (the row listed only with the
  package installed; DISARM FIRST / STOP RECORDING FIRST; Enter switches to the analog receiver; Back to HD brings
  kestrel-gnd back) are AnalogAscention's `packaging/fpvos/BOX-TESTS.md` B3 - B7; I will report them here.

## Questions

1. Placement: right after VRX Radio Firmware (and so before Link Profile when linked). Elsewhere better?
2. If `analogascention-ctl start` refuses before it touches HD (a file missing), kestrel-gnd keeps running and the
   row stays on STARTING; the reason is in AnalogAscention's log. Should the row show it instead (the script has
   `analogascention-ctl config` for a check that prints one line)?
