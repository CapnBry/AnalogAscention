# The analog radio image

`analogascention.img` is the firmware the AR8030 radio runs while the box is in analog mode. It is
[Open8030](https://github.com/gehee/Open8030) (open radio firmware for the AR8030, built on Zephyr) at commit
`61f4dc7093f61049491fa8732141c7b1a8f32ad5`, plus one patch, `open8030-analog.patch`. The patch changes four files
(`include/ar_usb_device.h`, `src/main.c`, `src/rf_device.c`, `src/usb_device.c`): the radio reads its receiver's
sample tap in a loop and streams the samples over USB, with the pauses of the capture loop placed in the video's
horizontal blanking; tuning and gain are register writes from the host. `docs/ARCHITECTURE.md` has the details.

The image is only ever loaded into the radio's RAM: the box's radio driver uploads it at each radio start-up
(fpvOS: `bb_only.sh` with `BB_FW=analogascention.img`). Nothing is written to the radio's or the box's flash, and
the next radio start-up (leaving analog mode, or a reboot) loads the normal firmware again.

The image is not kept in git. Build it (below), or take it from a release and check it.

## Check an image

The image built from this patch has this SHA-256 (2026-11-26: built by `build.sh` in a fresh clone and from the
development tree, byte-identical; it adds the antenna hold, LSYNC word 7 bits 24..25, to the image the picture was
tested with, `04095dd7...`):

    bec5f9a91733e9d144030eecc89690b725dd3d291e8c4304c3a0e774df669b9b  analogascention.img

It is also in `analogascention.img.sha256`, so in this directory:

```sh
sha256sum -c analogascention.img.sha256        # prints "analogascention.img: OK"
```

On the box (BusyBox has `sha256sum` too): `sha256sum /lib/firmware/analogascention.img`.

## Build it

```sh
firmware/build.sh [WORKDIR]        # default WORKDIR: build/open8030 in this repository
```

It clones Open8030 into WORKDIR (or reuses the clone there), checks out the pinned commit, applies the patch, and
builds with Open8030's own `./open8030 image --profile profiles/ascent-vrx-pro.c --cflags=-DAR_FORCE_USB`. The
result is copied to `firmware/analogascention.img` and its SHA-256 compared with `analogascention.img.sha256`
(exit status 2 if it differs).

### What the machine needs

| Needs | Why | Debian / Ubuntu package |
|---|---|---|
| Linux on x86_64 (WSL 2 works) | Open8030 pins a RISC-V compiler that is published for Linux x86_64 only | |
| git | the Open8030 clone, the Zephyr source | `git` |
| Python 3.12 or newer, with `venv` | Open8030's build tool, and a virtual environment for Zephyr's Python requirements | `python3`, `python3-venv` |
| CMake 3.20 or newer | Zephyr | `cmake` |
| The device tree compiler | Zephyr | `device-tree-compiler` |
| Network access on the first run, about 500 MB | Open8030's toolchain preparation, see below | |
| About 3 GB of disk in WORKDIR | the toolchain and Zephyr | |

`build.sh` checks each of these first and names what is missing. Nothing has to be installed system-wide besides
the packages above, and no root is needed.

### What the first run fetches

A fresh Open8030 clone has no toolchain. `build.sh` runs Open8030's own pinned preparation (`prepare()` in its
`tools/build.py`, the same as `./open8030 build --prepare` without the build), which puts everything into
`WORKDIR/.local` and checks every archive against the SHA-256 in Open8030's `toolchain.json`:

- Zephyr SDK 1.0.1, minimal (71 MB download) and its host tools;
- the `riscv64-zephyr-elf` compiler of that SDK (152 MB download);
- a Python virtual environment with Open8030's `requirements-build.txt` (west, ninja, pyelftools, PyYAML, ...);
- Zephyr v4.3.0 (commit `3568e1b6d5cd`), a shallow clone, and a `west` workspace around it.

Later runs reuse all of it. Variables:

| Variable | Effect |
|---|---|
| `AA_NO_DOWNLOAD=1` | never download: stop with a message if `WORKDIR/.local` is not prepared |
| `AA_ZEPHYR=<dir> AA_TOOLCHAIN=<dir> AA_PYTHON=<python>` | use a Zephyr tree, a `riscv64-zephyr-elf` directory and a Python with Open8030's requirements that are already on the machine (for example another Open8030 checkout's `.local/zephyr`, `.local/tools/zephyr-sdk-1.0.1/riscv64-zephyr-elf`, `.local/zephyr-venv/bin/python`, or a distribution build's own) |
| `OPEN8030_URL=<url>` | a mirror or fork of Open8030; it must contain the pinned commit |
| `AA_PROFILE=profiles/<board>.c` | another Open8030 board profile (another board; the SHA-256 then differs) |

### Reproducibility

The image is byte-for-byte reproducible. Checked on 2026-11-26 on Ubuntu 24.04 (WSL 2):

| Patch | Build | Result |
|---|---|---|
| current (with the antenna hold) | `build.sh` in a fresh clone in a new directory | `bec5f9a9...`, identical to the image built from the development tree |
| earlier (without the antenna hold) | fresh clone in a new directory, toolchain prepared from nothing (3 minutes in all) | `04095dd7...`, identical to the image the picture was tested with on the box |
| earlier | the same directory again | identical |
| earlier | another clone in another directory, with the first one's toolchain through `AA_ZEPHYR` / `AA_TOOLCHAIN` / `AA_PYTHON` | identical |

So neither the build directory nor the build time ends up in the image (Zephyr maps the source paths in its
macros, and Open8030's packer writes only lengths and checksums into the header). A different result means a
different input: the patch, the profile, or the toolchain.

A newer Open8030 needs the patch rebased; a system that builds Open8030 itself (fpvOS does, in its `open8030`
package) can apply `open8030-analog.patch` in that build instead of running this script.

## The radio config is not here

The radio driver uploads a JSON config together with the image (`BB_CFG`). That config's content is the radio
vendor's (`docs/THIRD_PARTY.md`), so this repository does not carry one: `analogascention-ctl start` makes it on the
box, each time, from the box's own HD config (`/lib/firmware/bb_config_gnd_open8030.json`, which fpvOS installs),
with its channel list (`baseband.basic.channel.freq`) replaced by the one frequency the receiver starts on,
`5737000` (5740 MHz less the receiver's 3 MHz LO offset; the receiver retunes by itself afterwards).
`packaging/fpvos/README.md` says how, and what is checked. `analogascention-ctl config` shows whether it can be made
on a box. During development the repository had the made file as `firmware/analogascention.json`; made from fpvOS
2026.10.beta4's config the new way, the result is the same JSON (only the whitespace differs). A board with
another RF front end needs its own HD config to start from.

## Licence

Open8030 is MIT-licensed; the patch is part of this repository and GPL-3.0-or-later. A built image also contains
Zephyr (Apache-2.0) and the compiler's runtime (GPL-3.0 with the GCC runtime library exception), as Open8030's
`THIRD_PARTY.md` lists. Everything needed to rebuild the image (the commit, the patch, the pinned toolchain) is
public, and `build.sh` rebuilds it to the same bytes.
