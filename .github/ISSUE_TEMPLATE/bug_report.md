---
name: Something does not work
about: The receiver, the menu, recording, or the switch between HD and analog
labels: bug
---

**What happened, and what you expected**

**The box and its software**
- Box (e.g. Caddx Ascent VRX Pro):
- fpvOS version (`cat /etc/fpvos-version`):
- AnalogAscention version (SYSTEM > About, or the start-up line of `/var/log/analogascention.log`):
- Radio image (`sha256sum /lib/firmware/analogascention.img`):
- How it was installed (fpvOS image with the package / `install-addon.sh`):

**The signal**
- Transmitter, channel / frequency, NTSC or PAL, distance:

**Logs** (from the box, after it happened)
- `/var/log/analogascention.log` and `.prev`
- `/var/log/ar8030-boot.log`
- for a switch that went wrong: what `analogascention-ctl start` / `stop` printed, and `dmesg | grep arlink | tail`

**How to make it happen again**
