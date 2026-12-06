---
name: Test report
about: Results of a test build's sessions (docs/TESTERS.txt), with the recordings and their reception logs
labels: test report
---

**Build:** (SYSTEM > About, e.g. 0.1.0-beta5; test image or add-on; SYSTEM > Radio image, "DMA fallback" seen?)

**Hardware**
- Camera:
- VTX and power (mW):
- Flight controller / OSD:
- Antennas on the quad:
- Antennas on the box (which on A, which on B, if you know):
- Screen or goggles, and its resolution / refresh rate:
- Where you flew (open field, trees, buildings):

**Sessions** (one battery each, the settings as docs/TESTERS.txt says; the .csv next to each recording notes them)

| Session | Range / picture against S1 (better / same / worse) | Worst moment (time in the recording) | Anything odd |
|---|---|---|---|
| S1 range and fades, the defaults (Sample path DMA; optional second battery on STANDARD) | - | | |
| S2 bench: hand over each antenna, both covered, VTX off | | | |
| S3 bench: channel changes, AUTO SEARCH, lens covered, still picture and OSD, specks, PAL | | | |
| S4 a long recording (25 min or more): plays to the end, colour at the end | | | |
| S5 heat: 30 min or more; HOT / CPU 1104 MHz seen (when), picture stuttered | | | |

**Files** (attach, or link if they are too big for GitHub's 25 MB: a cloud folder is fine)
- the recording (.mp4) and its reception log (.csv, same name) of each session
- Diagnostic capture .zip files of anything that looked wrong
