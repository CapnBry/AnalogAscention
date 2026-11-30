---
name: Something does not work
about: The receiver, the picture, the menu, recording, or the switch between HD and analog
labels: bug
---

**What happened, and what you expected**

**For a problem with the picture** (lettering, colour, noise, rolling, lines): please attach
1. a **diagnostic capture**: with the problem on screen, menu > SYSTEM > Diagnostic capture > OK. After a few
   seconds the row says SAVED and the help line names the file, e.g. `AnalogAscention_diag_20261129_075348.zip`, in
   the DVR folder of the card. Attach that .zip here as it is (about 18 MB; GitHub takes .zip files up to 25 MB). It
   holds one second of the radio's raw signal, the receiver's measurements and settings, and the end of its log:
   with it the problem can be replayed and fixed without your hardware. (Versions before the row existed: a DVR
   recording of a few seconds instead.)
2. if you can, a photo or a recording of the **same scene on another analog receiver or goggles**, so that we know
   what the picture should look like.

**The box and its software**
- Box (e.g. Caddx Ascent VRX Pro):
- fpvOS version (`cat /etc/fpvos-version`):
- AnalogAscention version (SYSTEM > About, or the start-up line of `/var/log/analogascention.log`):
- Radio image (`sha256sum /lib/firmware/analogascention.img`):
- How it was installed (fpvOS image with the package / `install-addon.sh`):
- Settings you changed from their defaults (PICTURE: Sharpness, Noise reduction, Colour; CHANNEL: Standard,
  Fine tune; SIGNAL: Gain, Antenna):

**The transmitting side** (the more of this the better: transmitters differ, and that is often the cause)
- Camera (make and model) and its video system setting (NTSC or PAL; 4:3 or 16:9):
- Video transmitter (make and model), its power, and the channel / frequency it is set to:
- Flight controller and its firmware with version (Betaflight / INAV / ArduPilot ...), and the OSD: analog OSD chip
  on the flight controller (AT7456E / MAX7456), or one in the camera or the transmitter, or none:
- The flight controller's OSD video system setting (AUTO / NTSC / PAL), and for Betaflight the output of `get max7456`
  and `get vcd` in the CLI:
- Antennas on both sides, and the distance:
- Does the same transmitter look right on another receiver? Does the problem go away with the OSD turned off?

**Logs** (from the box, after it happened; the diagnostic capture already holds the end of the first)
- `/var/log/analogascention.log` and `.prev`
- `/var/log/ar8030-boot.log`
- for a switch that went wrong: what `analogascention-ctl start` / `stop` printed, and `dmesg | grep arlink | tail`

**How to make it happen again**
