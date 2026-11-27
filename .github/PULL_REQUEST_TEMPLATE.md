**What this changes, and why**

**How it was tested** (be exact: what ran on which box, with or without a signal; what was only built or
desk-tested)
- [ ] `make`, `make test` (`bash ui/build.sh`), `bash packaging/fpvos/desktest.sh ash`
- [ ] on a box:

**If it can cost the picture** (anything in `engine/`, the display path, threads, priorities): dropped blocks,
lost frames, CPU per field, before and after.

**If it changes the radio image** (`firmware/open8030-analog.patch`): the new SHA-256 in
`firmware/analogascention.img.sha256`, reproduced with `firmware/build.sh` in a fresh clone.

By opening this pull request you agree that the change is licensed under GPL-3.0-or-later (`CONTRIBUTING.md`).
