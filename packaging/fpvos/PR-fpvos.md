# AnalogAscention: an analog 5.8 GHz receiver mode for the VRX Pro, as an optional package

*Text for the fpvOS pull request (https://github.com/gehee/fpvOS). Before it is opened: the AnalogAscention
repository is public, its v0.1.0-beta1 pre-release exists, the tarball's hash is in the package (`docs/RELEASING.md`, part
3), the branch is made again with `packaging/fpvos/fpvos-pr.sh` on a fork, and the tests of `BOX-TESTS.md` have
run. Replace the bracketed parts then; delete this paragraph.*

---

Hello! This proposes an optional package for the VRX Pro: [AnalogAscention](https://github.com/abdukir/AnalogAscention)
(GPL-3.0-or-later), which turns the VRX Pro into an analog 5.8 GHz FM video receiver on demand. The AR8030 has no
analog receiver; AnalogAscention loads a small analog image (Open8030 plus one patch, built reproducibly) into the
radio's RAM that streams the raw receive samples over USB, and demodulates the video on the RK3568's CPU (FM, line
and field lock, NTSC colour), with its own menu, recording (MPP) and HDMI output. HD mode is left exactly as it is;
the analog mode is entered from kestrel-gnd's menu and left from its own.

It is its own project, consumed here as a package: nothing of its code is copied into fpvOS.

## What the PR adds

Two commits, so the second can be dropped:

1. **`br-external/package/analogascention/`** (`Config.in`, `analogascention.mk`, `analogascention.hash`) and its
   `source` line in `br-external/Config.in`. A generic package: it downloads the v0.1.0-beta1 pre-release (the source tarball
   and the analog radio image, both hashed), builds the receiver against fpvOS's `rockchip-mpp` (recording and
   playback), and installs:

   | File | Size |
   |---|---|
   | `/usr/bin/analogascention` | 560 kB stripped (Buildroot build with MPP, 2026-11-27) |
   | `/usr/sbin/analogascention-ctl` | 16 kB |
   | `/etc/init.d/S75analogascention` | 2 kB |
   | `/lib/firmware/analogascention.img` | 154 kB |

   About 0.74 MB in all [measure again in the release's image]. Off unless a defconfig enables it.
2. **`ascentvrxpro_defconfig`**: `BR2_PACKAGE_ANALOGASCENTION=y`. Nothing of the package runs until the analog mode
   is started; the box boots into HD as before. (This follows how Open8030 is shipped: in the image, chosen at run
   time. If you would rather have it off by default, drop this commit and users enable it in `make menuconfig`,
   External options > analogascention.)

The menu row that starts it, RADIO > Analog Receiver, is a separate pull request to kestrel-gnd
([link]); the row only appears when `/usr/sbin/analogascention-ctl` is installed, so either can go in first.

## What it does not touch

- **HD mode**: no change to `S12splash`, `S60ar8030`, `S70kestrel`, `bb_only.sh`, the radio's firmware or configs,
  or kestrel-gnd's settings. Leaving analog mode runs `S60ar8030 restart` and `S70kestrel start`, as a boot does.
- **Flash**: nothing is written to the NAND or the radio's flash. The analog image is uploaded to the radio's RAM
  through `bb_only.sh` (`BB_FW` / `BB_CFG`) and is gone at the next radio start.
- **Vendor files**: none. The radio config the analog image needs is *made on the box* at each start from
  `/lib/firmware/bb_config_gnd_open8030.json` (fpvOS's own), with its `"freq"` list replaced by the start
  frequency and a check that nothing else changed; neither the AnalogAscention repository nor its releases carry
  a config. The analog image is built from Open8030 `61f4dc7` + a public patch, byte for byte reproducibly
  (sha256 `bec5f9a9...`).

## How it works on the box

`analogascention-ctl start`: checks its files and makes the radio config (refusing, with HD untouched, if it
cannot); `S70kestrel stop` and `S12splash stop`; points `firmware_class.path` at `/run/analogascention/fw` (where
the made config is) and runs `BB_FW=analogascention.img BB_CFG=analogascention.json /ar8030soc/bb_only.sh`; checks
`arlink`'s `fw_name`; sets the CPU governors to `performance` and moves the radio's USB interrupts to core 3 and the
card / RGA / codec interrupts to core 1 (each value saved first); runs the receiver under a supervisor. `stop` puts
every saved value back and restarts HD. Both run in a session of their own (`setsid`), so the program that calls
them can be the one they stop. If the radio does not come up with the analog image, or the receiver dies three
times within 10 s each, it goes back to HD by itself. `S75analogascention` starts the analog mode at boot only
when the receiver's own setting Start-up is REMEMBER and analog was the mode in use when the box went off.

## How it was tested

[Fill in from `BOX-TESTS.md` once run. As of 2026-11-27:]

- On the VRX Pro (one unit, fpvOS 2026.10.beta4 with the receiver installed by hand): the analog receiver itself
  with a real camera (NTSC colour, search, recording, 59.94 Hz HDMI without dropped fields), and switching HD ->
  analog -> HD with an earlier version of `analogascention-ctl`.
- Built: the package in Buildroot 2025.11.3 inside this tree (`make analogascention`, with MPP: dynamic,
  `NEEDED librockchip_mpp.so.1`), the package's download path against a local server standing in for the release
  (both hashes checked), and `make ascentvrxpro_defconfig` with the second commit (the option ends up `=y`).
  [A complete image: built / not built.]
- Desk-tested: `analogascention-ctl`, `S75analogascention` and the installer against a fake fpvOS (fake sysfs,
  init scripts and radio bring-up), 208 checks under BusyBox ash and dash.
- Not yet: this image booted on the box, the start-up mode across a reboot, the made config loaded into a radio,
  the kestrel-gnd row on screen. [Replace with the results of `BOX-TESTS.md`.]

How to try it: build the VRX Pro image as usual, then in kestrel-gnd's menu RADIO > Analog Receiver (with the
kestrel-gnd PR), or `analogascention-ctl start` over ssh; back with the receiver's SYSTEM > Back to HD,
`analogascention-ctl stop`, or a reboot.

## Questions for you

1. **The radio config.** Making it from `bb_config_gnd_open8030.json` at each start keeps vendor data out of both
   projects, and follows your config as it changes (it keeps your Link Profile section; the analog image, an older
   Open8030, ignores what it does not know [to be confirmed on the box]). Is that file name a stable interface, or
   would you rather the package read `open8030.json`?
2. **The analog image as a release asset.** The package downloads a prebuilt `analogascention.img` (hashed). fpvOS
   already builds Open8030 from source (`open8030` package, its RISC-V toolchain); building the analog image there
   instead would need Open8030 at `61f4dc7` plus the patch, next to your pin (`6efc12c`). Would you prefer that?
3. **`firmware_class.path`.** The script sets the kernel's one extra firmware directory while the analog mode runs
   and puts the previous value back. Does anything else in fpvOS use it?
4. **Governors and interrupt affinities** change while the analog mode runs (the demodulator needs three cores at
   full clock, core 0 free for the picture thread), and are put back on leaving it. Acceptable?
5. **Recording**: the package links the receiver against `librockchip_mpp.so.1` when `BR2_PACKAGE_ROCKCHIP_MPP=y`
   (dynamic); without MPP it builds static, without recording. Fine as it is?
6. **Init order**: `S75analogascention` after `S70kestrel`, so that HD starts as always and the analog mode takes
   over when asked to. Is S75 free for this in your plans?
7. The interfaces the script relies on: `S12splash stop`, `S60ar8030 restart`, `S70kestrel start|stop`,
   `bb_only.sh` with `BB_FW` / `BB_CFG` and its exit status, `arlink`'s `fw_name` / `cfg_name` parameters. If any
   of them is going to change, a note would let AnalogAscention follow.
