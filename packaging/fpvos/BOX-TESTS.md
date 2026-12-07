# Tests that need the box

What has to run on a real Caddx Ascent VRX Pro before the fpvOS and kestrel-gnd pull requests can say "tested":
everything in `packaging/` so far has run on a PC only (a fake fpvOS, Buildroot builds, a compile check). Planned
for one sitting of about two hours, owner and tester together. Two rules hold throughout: **nothing is flashed to
the box**, and **no reboot of the owner's own card** without his explicit go. The tests that need a reboot run on
a second SD card.

## Before the sitting (on the PC)

1. A second microSD card, 2 GB or more (the image is about 1.1 GB; the rest becomes the recordings partition).
   Label it ("TEST"), so it cannot be mistaken for the owner's card.
2. The test image: fpvOS from its `analogascention` branch (made by `packaging/fpvos/fpvos-pr.sh`), with
   kestrel-gnd from its `analog-receiver-row` branch and AnalogAscention from this working tree:

   ```sh
   # in the fpvOS clone with the branch (git clone --recurse-submodules ..., then fpvos-pr.sh)
   scripts/extract-ascent-vrx-pro-firmware.py          # fpvOS's vendor files, from Caddx's public stock firmware
   mkdir -p output/ascent-vrx-pro
   printf '%s\n' "ANALOGASCENTION_OVERRIDE_SRCDIR = /path/to/AnalogAscention" \
                 "KESTREL_OVERRIDE_SRCDIR = /path/to/kestrel-gnd" > output/ascent-vrx-pro/local.mk
   (cd /path/to/AnalogAscention && firmware/build.sh)   # the radio image into the source tree
   ./build.sh                                           # about 30 GB of disk; output/ascent-vrx-pro/images/
   ```

   (The image of 2026-11-28 was built so, from the release commit. With the v0.1.0-beta1 release on GitHub the
   package can download it instead: the `ANALOGASCENTION_OVERRIDE_SRCDIR` line and `firmware/build.sh` go.)
3. Flash the image to the second card, on Windows, as in "The second card, on Windows" below. The owner's card is
   never in the PC's card reader while this happens.

## The second card, on Windows (step by step)

The owner's own card stays as it is throughout: it is not written, not formatted, and not even in the PC while the
test card is made.

1. **Put the owner's card away first.** If it is in the VRX Pro, leave it there and leave the box off (or take it
   out and put it in its case, marked "OWN"). It is not put into the PC's reader at any point of this procedure.
2. **The image file.** The build leaves it in its output directory, `output/ascent-vrx-pro/images/` of the fpvOS
   clone (built in WSL: reachable from Windows as `\\wsl.localhost\<distribution>\<path to the clone>\output\...`):
   `fpvos-vrxpro-2026.11.beta1+g9c8285f5.img.xz` (63 MB compressed, 1.1 GB once written; built on 2026-11-28 from
   fpvOS `fe52988` with the `analogascention` branch, kestrel-gnd `73df162` with the row, and AnalogAscention
   `f7a9278` (0.1.0-beta1, with the scheduling fix); the name carries fpvOS's version, `2026.11.beta1+g9c8285f5`: it is a test image, not an fpvOS
   release). Copy it to a folder on the PC (Explorer, or PowerShell `Copy-Item`) and check it, in PowerShell:

   ```powershell
   Get-FileHash .\fpvos-vrxpro-2026.11.beta1+g9c8285f5.img.xz -Algorithm SHA256
   # must be b2e93bf54ff5162a284257e539015ba4a3563aafd1c396982251923e009c77a3
   ```

3. **Only the test card in the reader.** No other SD card, no USB stick plugged in. Insert the new card (2 GB or
   more; it will be erased completely).
4. **Make sure which disk it is**, in PowerShell:

   ```powershell
   Get-Disk | Format-Table Number, FriendlyName, BusType, Size, PartitionStyle
   ```

   The card is the one with BusType `SD` or `USB` and the card's size (a 32 GB card shows about 29.7 GB). The PC's
   own disks are `NVMe` / `SATA` / `RAID`. If two disks could be the card, stop and take the other one out.
5. **Flash with balenaEtcher** (https://etcher.balena.io/, as fpvOS's `docs/INSTALL.md` says): Flash from file:
   the `.img.xz` (no need to unpack it); Select target: the card, with the size seen in step 4 - Etcher hides the
   system disks, do not tick "Show hidden"; Flash! Etcher writes and then verifies the card.
6. **Windows will offer to format the card** ("You need to format the disk in drive X: before you can use it") for
   the Linux partitions it cannot read: always **Cancel**. Formatting would erase the test image (never the owner's
   card, which is not in the PC).
7. Take the card out, write "TEST" on it (a sticker on the card's back, not over its contacts).
8. **At the box:** box off; the owner's card out, into its case marked "OWN"; the TEST card in; box on. fpvOS's first
   boot on a new card takes longer (it extends the partitions and makes the recordings partition, and may restart
   once).
9. **Afterwards:** box off; TEST card out; the owner's card back in; box on: his fpvOS exactly as it was.

## Part A: the owner's own card, no reboot (about 30 minutes)

AnalogAscention put on the running card with `install-addon.sh` (it writes four files to the card and removes them
again with `install-addon.sh remove`); fpvOS itself is not changed.

| # | Do | Expect |
|---|---|---|
| A1 | `sh install-addon.sh` (from the release's add-on bundle, or the files of this tree) | "installed", and "radio config OK: N bytes, from /lib/firmware/bb_config_gnd_open8030.json" |
| A2 | `sh boxtest.sh 2>&1 \| tee /root/boxtest.log` (this directory) | `0 failed`. It runs start / stop, a receiver that crashes at once, and a start without an HD config, and checks radio firmware, config, firmware path, governors, interrupt affinities, marker and state after each. Watch the screen while it runs: HD picture -> analog start screen -> HD picture, three times |
| A3 | the **generated radio config reaches the radio**: during A2's 30 s in analog mode, a camera on 5740 MHz (F4) | a picture as before; `dmesg \| grep arlink` shows the image `and analogascention.json`; the log `/var/log/analogascention.log` shows the lock. This is the first time a config made from the box's current fpvOS reaches the radio (`docs/THIRD_PARTY.md`) |
| A4 | `analogascention-ctl start` from an ssh session, then close the ssh window | analog mode stays (the script works in a session of its own) |
| A5 | in analog mode: SYSTEM > Back to HD, OK twice, on the screen | HD comes back; `analogascention-ctl status` says "not running" |
| A6 | `sh install-addon.sh remove` | the four files gone; HD as before |

## Part B: the second card (reboots allowed on this card only, with the owner's go)

Power off, take the owner's card out (into its case, labelled), put the TEST card in, power on. Everything below
happens on the TEST card; at the end the owner's card goes back in.

**Run so far** (2026-11-28, image `fpvos-vrxpro-2026.11.beta1+gf996ea46`, the owner's VRX Pro): B1 in part (fpvOS
booted, HD menu up; the link with an air unit not looked at), B2, B3 (the row listed), B6 (the analog picture
locked, with the radio config made on the box). B6 showed a damaged picture once a second: the receiver had
inherited kestrel-gnd's SCHED_FIFO 10 through the row's `posix_spawn` and ran into the kernel's real-time limit
(fixed: `CHANGELOG.md`; in the image `fpvos-vrxpro-2026.11.beta1+g9c8285f5` above). A start at boot through `S75analogascention` with Start-up: REMEMBER once (analog
picture 12.5 s after power), not yet the power-cut and reboot steps as written below.
On `fpvos-vrxpro-2026.11.beta1+g9c8285f5` (with the fix, the published test image) the owner used HD with his air unit (B1's link), the analog mode from the row without the once-a-second damage (B6), and SYSTEM > Back to HD
(B7), a few seconds each way. Still to run: B4, B5, B8 - B14.

| # | Do | Expect |
|---|---|---|
| B1 | first boot | fpvOS starts in HD as usual: kestrel-gnd's picture with the air unit; the analog mode does nothing by itself |
| B2 | `ls -l /usr/bin/analogascention /usr/sbin/analogascention-ctl /etc/init.d/S75analogascention /lib/firmware/analogascention.img` | all four there, from the package |
| B3 | **the launcher row**: kestrel-gnd menu, RADIO | "Analog Receiver" right after "VRX Radio Firmware" (linked and unlinked); help text shown; hint "ENTER: START" |
| B4 | RADIO > Analog Receiver, Enter, with the air unit **armed** (props off) | "DISARM FIRST", nothing else happens |
| B5 | the same while kestrel-gnd records | "STOP RECORDING FIRST" |
| B6 | Enter, disarmed, not recording | "STARTING", kestrel-gnd's picture goes, the analog receiver comes up within about 20 s; `/var/log/kestrel-gnd.log` shows a clean exit |
| B7 | SYSTEM > Back to HD | kestrel-gnd back, linked to the air unit again |
| B8 | `sh boxtest.sh` | `0 failed` (as A2, on the packaged files) |
| B9 | **start-up mode**: in analog mode set SYSTEM > Start-up: REMEMBER; wait 5 s (the setting is saved); power off (pull the power), power on | the box comes up in analog mode by itself (`/var/log/analogascention-boot.log` says "start-up mode REMEMBER"); time from power to picture noted |
| B10 | SYSTEM > Back to HD; power cycle | comes up in HD (Back to HD removed the marker) |
| B11 | REMEMBER, analog mode, `reboot` (an orderly one) | comes up in analog mode (the init script's stop keeps the marker) |
| B12 | set Start-up: ALWAYS HD, go to analog, power cycle | comes up in HD |
| B13 | REMEMBER, analog mode, then on ssh `mv /lib/firmware/analogascention.img /root/`; power cycle | comes up in HD; `/var/log/analogascention-boot.log` names the missing image; then `mv /root/analogascention.img /lib/firmware/` |
| B14 | fpvOS's own functions after all this: HD link, DVR in HD, WiFi AP if used | as before |

**The logs are in RAM**: fpvOS's `/var/log` is a link to `/tmp`, a tmpfs, so every power cycle or reboot clears
them. Before each power cycle (after B8, B9, B13, and after anything unexpected) save them to the recordings
partition, which a PC reads afterwards:

```sh
dmesg > /tmp/dmesg.txt; cp /root/boxtest.log /tmp/ 2>/dev/null
cd /tmp && tar czf /media/dvr/aa-logs-$(date +%H%M%S).tar.gz $(ls *.log* *.txt)
```

They hold `analogascention.log` (+ `.prev`), `analogascention-boot.log`, `ar8030-boot.log`, `kestrel-gnd.log`
(+ `.prev`, `.first`), the kernel log and `boxtest.log`.

Afterwards: power off, TEST card out, the owner's card back in, power on: the owner's fpvOS as it was.

## USB video (experimental, from 0.1.0-beta6; about 15 minutes, the box in analog mode, no reboot)

The webcam on the USB-C port (SYSTEM > USB video). Nothing is written to the card but the setting; a reboot gives
fpvOS's own USB setup in any case.

1. A PC on the USB-C port (Windows natively, not through usbipd), analog mode running. SYSTEM > USB video ON. The
   PC sounds "device plugged in" once; in Device Manager a camera "AnalogAscention" appears next to the network and
   serial port (PowerShell: `Get-PnpDevice -Class Camera`). Open the Camera app (or VLC: Media > Open Capture
   Device): the analog picture, moving smoothly (MJPEG 59.94 / 50 a second). Wave a hand in front of the camera:
   the PC picture follows the HDMI one within a few frames.
2. While it shows, the HDMI picture as before (no drops on the capture card), the menu works, REC works.
3. A phone (Android, USB-C cable or OTG adapter, an app such as "USB Camera"): the picture there too.
4. SYSTEM > USB video OFF: the camera goes away, the USB network / serial port come back within ~2 s.
5. USB video ON, then analog mode stopped from the menu (Back to HD): the camera goes, the USB network is back as
   in HD mode (`ls /sys/kernel/config/usb_gadget/*/functions` has no `uvc.aa`).

## What the tests answer, for the pull requests

| Question | Test |
|---|---|
| A complete fpvOS image with the package builds and boots | B1, B2 |
| The launcher row on screen, its guards | B3 - B7 |
| The start-up mode after a reboot / power cut | B9 - B13 |
| The generated radio config reaches the radio, the picture is as before | A3 |
| The switch and its fallbacks with the real init scripts, radio and display | A2, A4, A5, B8 |
