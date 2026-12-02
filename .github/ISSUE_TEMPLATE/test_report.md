---
name: Test report
about: Results of a test build's sessions (docs/TESTERS.txt), with the recordings and their reception logs
labels: test report
---

**Build:** (e.g. 0.1.0-beta4-test1)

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
| S1 baseline | - | | |
| S2 Diversity PER LINE | | | |
| S3 Diversity LAST-LINE PROBE | | | |
| S4 PER LINE + Weak signal assist AUTO | | | |
| S5 + Fade hold 0.5 s (does the frozen picture help or bother?) | | | |
| S6 picture: Level colour fix ON / OFF, Goggle look, Field display | | | |

**Files** (attach, or link if they are too big for GitHub's 25 MB: a cloud folder is fine)
- the recording (.mp4) and its reception log (.csv, same name) of each session
- Diagnostic capture .zip files of anything that looked wrong
