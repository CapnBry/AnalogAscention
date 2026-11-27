# What this code builds on

AnalogAscention itself is GPL-3.0-or-later (`LICENSE`). These files in the repository, or in what it builds, come
from elsewhere. Each row was checked against the file's own header and, where there is one, against the upstream
file (2026-11-26; again 2026-11-27 for the files added since: `app/audio.c` and `engine/aa_latdbg.*` are this
project's own).

| Part | Files | Origin | Licence | Note |
|---|---|---|---|---|
| Radio link client | `engine/arlink.c`, `engine/arlink.h` | [ar_libre](https://github.com/gehee/ar_libre) `lib/arlink.c`, `lib/arlink.h` at commit `aa94f45` (the one fpvOS pins) | GPL-2.0-or-later (SPDX line in each file; ar_libre's `LICENSE` is the GPL 2) | changed here (2026-11, said at the top of each file as GPL-2.0 section 2(a) asks): three small functions added (`arlink_post`, `arlink_set_heartbeat`, `arlink_devfd`, each marked `AnalogAscention:` in a comment), the include path of `arlink_uapi.h`, and the header comments (that notice; ar_libre's own documents and driver named as ar_libre's) |
| arlink driver interface | `engine/arlink_uapi.h` | ar_libre `driver/arlink_uapi.h`, `aa94f45` | GPL-2.0-or-later WITH Linux-syscall-note | unchanged |
| Request size table | `engine/ioctl_sizes.inc` | ar_libre `lib/ioctl_sizes.inc`, `aa94f45` | GPL-2.0-or-later | unchanged |
| Open8030 radio firmware | not included: `firmware/open8030-analog.patch` is a patch against it | [Open8030](https://github.com/gehee/Open8030) commit `61f4dc7` | MIT | the patch is part of this repository, GPL-3.0-or-later |
| The built radio image | `firmware/analogascention.img` (not in git; built by `firmware/build.sh`, or a release asset) | Open8030 + the patch, built with Open8030's pinned Zephyr and compiler | MIT (Open8030), Apache-2.0 (Zephyr), GPL-3.0 with the GCC runtime library exception (libgcc), GPL-3.0-or-later (the patch) | everything needed to rebuild it is public, and it rebuilds to the same bytes (`firmware/README.md`) |
| Radio config | **not included**: made on the box at each start, from the box's own HD config | the box's fpvOS (see below) | the radio vendor's, none stated | not distributed by this project |
| Rockchip MPP (only with recording and playback) | not included: its headers at build time, `librockchip_mpp.so.1` on the box | https://github.com/rockchip-linux/mpp (CI and the release workflow build it from the commit fpvOS pins, `ed377c99`, to link against; it is not shipped) | Apache-2.0, MIT | linked dynamically |
| Linux kernel interface headers (`sound/asound.h` for the HDMI sound, DRM, `linux/...`) | not included: the toolchain's system headers | the Linux kernel | GPL-2.0 WITH Linux-syscall-note | used as interfaces only |
| Rockchip RGA, `librga.so.2` (optional) | not included: looked up with `dlopen` when a recording starts | the box's own library | (the box's) | `app/dvr.c` declares the few im2d types it passes (`rga_buffer_t` as of im2d API 1.10) itself |
| stb_truetype v1.28, stb_image_write v1.16 | `ui/third_party/` | Sean Barrett, https://github.com/nothings/stb | public domain or MIT, at the user's choice (`ui/third_party/LICENSE-stb.txt`) | stb_truetype renders the menu's text; stb_image_write is used by the menu test only |
| Chakra Petch font (SemiBold, Bold) | `ui/font/*.ttf`, and `ui/font/font_data.h` made from them by `gen_font.py` | Copyright 2018 The Chakra Petch Project Authors; taken from Google Fonts (`ofl/chakrapetch`) | SIL Open Font License 1.1 (`ui/font/OFL-ChakraPetch.txt`) | embedded in the application; the OFL allows that, with its text alongside |

## How the licences combine

The application links GPL-2.0-or-later code (the radio link client) with GPL-3.0-or-later code, so the
application as a whole is distributed under the GPL 3. The stb files (public domain or MIT) and the font (OFL 1.1)
can be part of a GPL program and keep their own terms. The firmware patch modifies MIT code; as part of this
repository it is GPL-3.0-or-later, so a radio image built with it is GPL-3.0-or-later too, with the Zephyr and
libgcc parts under their own terms.

## The radio config: why it is not in this repository

The radio driver uploads a JSON config with the image. During development the repository carried one,
`firmware/analogascention.json`. What it was, found by comparing it with the configs on the box and in fpvOS
(2026-11-26):

- The VRX Pro's radio config as fpvOS 2026.10.beta4 installs it (`/lib/firmware/bb_config_gnd_open8030.json`), with
  the 42-entry channel list (`baseband.basic.channel.freq`) replaced by the single entry `5737000`, written again by
  Python's `json.dump(..., indent=1)` with CRLF line ends. Every other value was the same; that recipe reproduced
  the file byte for byte.
- fpvOS makes that file at build time (its `open8030` package, `gnd-config.py`) from the stock VRX Pro config,
  `bb_config_gnd_pro.json`, which comes out of Caddx's stock firmware. fpvOS's `vendor/MANIFEST` lists that stock
  file among the "vendor-origin files fpvOS needs but does not distribute".
- So its content is Caddx's (Artosyn's) radio configuration with fpvOS's and this project's edits. No licence comes
  with it, and this repository's GPL cannot cover it.

Decided (2026-11-26): the file is not distributed. `analogascention-ctl start` makes the config on the box, each
time, from the box's own `/lib/firmware/bb_config_gnd_open8030.json`, with the channel list replaced by the start
frequency, and checks that nothing else changed (`packaging/fpvos/README.md`). Made from the 2026.10.beta4 file, the
result is the same JSON as the old `firmware/analogascention.json`. Neither the repository, nor a release, nor the
Buildroot package contains vendor data.
