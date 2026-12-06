# Installing AnalogAscention

AnalogAscention runs on a **Caddx Ascent VRX Pro** with **[fpvOS](https://github.com/gehee/fpvOS)**, the open
system for these receivers. The box keeps its HD digital mode; analog is a second mode you switch to from the menu.

There are three ways to get it, from the simplest:

| Way | For | What you need |
|---|---|---|
| [A. Test image](#a-test-image-recommended) | everyone, testers | a microSD card you can erase |
| [B. Add-on on your fpvOS card](#b-add-on-on-an-fpvos-card-you-already-use) | fpvOS users who want to keep their card | ssh access to the box |
| [C. fpvOS with the package](#c-an-fpvos-build-with-the-package) | people who build fpvOS | a Buildroot build of fpvOS |

**Where it stands in fpvOS.** The package and the RADIO > Analog Receiver menu row were merged into fpvOS's `next`
branch on 2026-11-28 (gehee/fpvOS#19, gehee/kestrel-gnd#16; the 0.1.0-beta3 update in gehee/fpvOS#26). No fpvOS
release carries it yet. Until one does, this project publishes the test image below. A deeper integration, with
the analog mode inside fpvOS's own program, is under review (gehee/kestrel-gnd#21).

## Before you start

- A Caddx Ascent VRX Pro. Other boxes are not supported ([PORTING.md](PORTING.md) says what another board needs).
- A screen or goggles with an HDMI input.
- An analog 5.8 GHz video transmitter to receive. Use pit mode or low power on the bench.
- Your normal antennas on both of the box's ports: analog mode uses both.

## A. Test image (recommended)

A test image is fpvOS (a development snapshot, not an fpvOS release) with AnalogAscention and the menu row built in,
made by this project. It is not an official fpvOS build: report problems here, not to fpvOS.
From 0.1.0-beta5 on, the test image also carries the DMA radio images (the DMA path with antenna diversity is the
default) and a kernel at 1000 timer ticks a second (`CONFIG_HZ_1000`, the only kernel change;
it makes Display LOW DELAY's delay smaller). The add-on (part B) keeps the card's own kernel.

1. **Download** from the [Releases page](https://github.com/abdukir/AnalogAscention/releases). The image is the
   file named `fpvOS-vrxpro-snapshot-<fpvOS commit>-analogascention-<version>.img.xz`. For 0.1.0-beta5:
   [`fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta5.img.xz`](https://github.com/abdukir/AnalogAscention/releases/download/v0.1.0-beta5/fpvOS-vrxpro-snapshot-fe52988-analogascention-0.1.0-beta5.img.xz)
   (about 63 MB). The release's `INSTALL-image.txt` says the same as this page for that image.
2. **Check it** (optional): `SHA256SUMS-image` on the same page lists its checksum.
   ```sh
   sha256sum -c SHA256SUMS-image --ignore-missing
   ```
3. **Flash** it to a microSD card exactly as an fpvOS release: fpvOS's
   [install guide](https://github.com/gehee/fpvOS/blob/main/docs/INSTALL.md), "1. Flash the card" (balenaEtcher,
   the `.img.xz` as it is). Writing a card erases it, with its fpvOS settings and recordings: use a spare card if
   you can. Air units bound under the stock firmware are picked up again at boot; one bound only under fpvOS needs
   a new bind.
4. **Boot.** The box comes up in HD, as fpvOS always does (the first boot on a new card takes a little longer).
5. **Switch to analog:** fpvOS's menu > RADIO > Analog Receiver, OK. The radio firmware is reloaded, which takes
   about 15 to 20 seconds; then the analog picture appears.
6. **Find your transmitter:** OK opens the channel panel; pick a channel, or AUTO SEARCH to scan all 88.

Back to HD: the receiver's menu, SYSTEM > Back to HD, OK twice. Or switch the box off and on.

To return to your previous setup, put your old card back, or flash an official fpvOS release.

## B. Add-on on an fpvOS card you already use

For fpvOS 2026.10.beta4 and later on the VRX Pro. It adds four files to the card and changes nothing else.

1. From the [Releases page](https://github.com/abdukir/AnalogAscention/releases), download
   `analogascention-<version>-fpvos-addon.tar.gz` (for 0.1.0-beta5:
   `analogascention-0.1.0-beta5-fpvos-addon.tar.gz`) and, if you like, `SHA256SUMS` to check it.
2. Copy it to the box and unpack it there. `<box address>` is how you reach the box over ssh (see fpvOS's
   documentation); the box has no sftp, so `scp` needs `-O`, and its BusyBox `tar` has no `-z`, so the bundle is
   unpacked through `gunzip`.
   ```sh
   scp -O analogascention-0.1.0-beta5-fpvos-addon.tar.gz root@<box address>:/tmp/
   ssh root@<box address>
   cd /tmp && gunzip -c analogascention-0.1.0-beta5-fpvos-addon.tar.gz | tar xf - && cd analogascention-0.1.0-beta5-fpvos-addon
   sh install-addon.sh
   ```
   `install-addon.sh` copies `analogascention` to `/usr/bin`, `analogascention-ctl` to `/usr/sbin`,
   `S75analogascention` to `/etc/init.d` and the radio image `analogascention.img` to `/lib/firmware`. It then
   checks that the radio config for analog mode can be made from the box's own HD config, and says so. The DMA
   radio images (`analogascention-dmadiv.img`, `analogascention-dmawide.img`) are installed too when they are in
   the directory; from 0.1.0-beta5 on the add-on carries them, and the receiver then runs the DMA
   path with antenna diversity by default. Without them it runs the standard path.
3. Start analog mode:
   - from fpvOS's menu, RADIO > Analog Receiver, if your fpvOS build has that row (fpvOS's `next` branch since
     2026-11-28, and the test images);
   - otherwise over ssh: `analogascention-ctl start`.

Over ssh:

```sh
analogascention-ctl start        # HD stops, the analog radio image is loaded, the receiver starts
analogascention-ctl stop         # back to HD (also: SYSTEM > Back to HD, or a reboot)
analogascention-ctl status       # which mode is running
sh install-addon.sh remove       # removes the four files again (your settings stay in /etc/analogascention.conf)
```

To update, run `install-addon.sh` from a newer add-on bundle (leave analog mode first: it refuses while the
receiver runs).

## C. An fpvOS build with the package

The Buildroot package is in [`packaging/buildroot/analogascention/`](../packaging/buildroot/analogascention). In an
fpvOS tree it takes one directory and two lines (`BR2_PACKAGE_ANALOGASCENTION=y` in the board's defconfig);
fpvOS's `next` branch has it already. Details, including building from a local checkout instead of a release:
[packaging/fpvos/README.md](../packaging/fpvos/README.md). For other Linux systems: [INTEGRATION.md](INTEGRATION.md).

## Start-up mode

SYSTEM > Start-up decides what the box starts in after power-on:

- **ALWAYS HD** (default): it always starts in HD; analog is one menu row away.
- **REMEMBER**: a box switched off in analog mode starts in analog mode again (about 12 to 13 seconds from power to
  the analog picture, measured once on the test image).

If the box would start in analog mode and you cannot use its menu: over ssh `analogascention-ctl stop`; or with
the card in a PC, delete `/etc/analogascention.mode` on its root partition (or set `startup: 0` in
`/etc/analogascention.conf`).

## If it does not work

| What you see | What to do |
|---|---|
| Analog Receiver does nothing, the box stays in HD | Analog mode refused to start before touching HD (a missing file, or a radio config it could not make). The reason is in `/var/log/analogascention.log`, or run `analogascention-ctl start` over ssh to see it. |
| The box goes back to HD by itself | The radio did not come up with the analog image, or the receiver stopped three times. Send `/var/log/analogascention.log` and `/var/log/ar8030-boot.log` ([TESTING.md](TESTING.md)). |
| NO SIGNAL | Check the channel (CHANNEL tab or the panel) or run AUTO SEARCH. Check the transmitter's power and both antennas. |
| The picture rolls or has no colour | Set CHANNEL > Standard to the camera's system (NTSC or PAL) by hand. |
| Black screen on the monitor | SIGNAL > Resolution and Refresh rate: AUTO. A mode you set is undone after 10 s unless you confirm it. |
| Anything else in the picture | SYSTEM > Diagnostic capture with the problem on screen, then [report it](TESTING.md#how-to-report). |

## Safety

- The analog radio image is only ever loaded into the radio's RAM. Nothing is written to the radio's flash or the
  box's internal memory; everything lives on the SD card.
- HD mode is not changed. Leaving analog mode restarts the normal radio firmware and fpvOS's program as at boot.
- Keep both antennas on. Analog mode only receives, but in HD mode the box also transmits.
- Do not switch modes in flight: the picture is gone for the seconds the switch takes. The fpvOS menu row refuses
  while the aircraft is armed.
