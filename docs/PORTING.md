# Bringing up another board

Everything here was developed on one Caddx Ascent VRX Pro. What another board with an AR8030 needs:

## Hard requirements

| Requirement | Why | VRX Pro |
|---|---|---|
| About three fast CPU cores to spare | The demodulator runs three worker threads at 85 to 90 % each plus a tracking thread at about 75 %, on Cortex-A55 at 2 GHz | RK3568, 4 x A55 |
| The radio's sample stream at full rate on the host | About 17 MB/s over the radio's USB link; a slower transport loses frames | internal high-speed USB |
| A way to load a radio image into RAM | The analog image replaces the normal one while the mode runs | fpvOS `bb_only.sh` with `BB_FW` / `BB_CFG` |
| The `arlink` kernel driver and its request / socket interface | The engine talks to the radio through it | fpvOS (ar_libre) |

A board with a two-core host (the regular Ascent VRX, for example) is expected to be too slow; that is an estimate
from the CPU use above, nobody has tried it.

## What to write

1. **Board file**, `app/boards/<name>.c` (copy `ascent_vrx_pro.c`): where the front keys are read (ADC file, full
   scale, the voltage of each key, the window), the display device, where settings and recordings live, the
   temperature file, the command that leaves analog mode. Build with `make BOARD=<name>`.
2. **Radio image profile**: `firmware/build.sh` builds with Open8030's `profiles/ascent-vrx-pro.c`; set
   `AA_PROFILE` to the board's profile. The radio config is made on the box from the box's own HD config
   (`analogascention-ctl`, `CFG_SRC`: its channel list replaced by the start frequency); a board whose HD config
   lives elsewhere sets `AA_CFG_SRC`, and a board with a different RF front end needs an HD config that suits it.
3. **Mode switch**: `packaging/fpvos/analogascention-ctl` is fpvOS-specific in six places: stopping and starting
   the host's video program and its splash (`S70kestrel`, `S12splash`), the radio bring-up call (`bb_only.sh` with
   `BB_FW` / `BB_CFG`, and the driver's `fw_name` parameter it checks afterwards), restarting the normal radio
   firmware (`S60ar8030 restart`), the firmware search path, the HD radio config the analog one is made from
   (`/lib/firmware/bb_config_gnd_open8030.json`, `AA_CFG_SRC`), and the names of the interrupts that are moved off
   core 0. `S75analogascention` (start-up mode) assumes it runs after the radio bring-up and the HD program's
   init scripts.
4. **Display**: `app/drmout.c` uses plain DRM/KMS with two extra planes: an NV12 plane for the picture (scaled by the
   display hardware) and an ARGB8888 plane above it for the menu. It was written against Rockchip's VOP2 (plane
   properties `zpos`, `pixel blend mode`, `COLOR_ENCODING`, `COLOR_RANGE`; connector properties `brightness`,
   `contrast`, `saturation`, `hue`). `app/drmprops.c` is a small tool that lists what a board offers. The mode is
   chosen from the sink's list by `app/modepick.c` (native size at the camera's rate where offered, else 1080p, else
   720p; at most 594 MHz, `AA_MAX_PIXCLK_KHZ`, and the display controller's 4096 x 2304; automatically at most
   2560x1600, `AA_AUTO_MAX`, because the RK3568 commits a refresh late at 3840x2160: change these for another SoC),
   or from the menu. The menu buffer is at most 1280x720 (AA_MENU_MAX) and scaled by its plane; a plane that cannot scale
   gets a screen-sized buffer. Hot-plug: the kernel's uevents work everywhere; the board file's `display` hooks
   (optional) add `sink_id` (the screen's EDID identity read straight over DDC: catches a re-plug the kernel missed)
   and `redetect` (make the kernel read the screen again; sysfs status `off` + `detect` on the VRX Pro).
5. **Display lock (optional)**: holding the refresh in step with the camera (`AA_VSYNC_LOCK`, docs/LATENCY.md) needs
   the display controller's frame length, which no DRM interface offers: the board file's `frame_length` hook
   (open / take_mode / set_total / restore). `ascent_vrx_pro.c` has it for the RK3568 / RK3566 VOP2 (the
   `DSP_VTOTAL_VS_END` register through `/dev/mem`); a board without it leaves `frame_length` NULL and the lock off
   (the menu then hides Refresh Sync). The lock (`app/vlock.c`) works in any mode: `take_mode` gets the mode's
   vtotal and sync width, `set_total` total lines; the limits are a share of the frame, not a line count. `make
   apptest` runs it against a model of the display: change the model's register behaviour there to check another
   SoC's semantics before trying it on a box.
6. **HDMI sound (optional)**: the board file's `audio_dev` names the HDMI output's kernel PCM playback device
   (`/dev/snd/pcmC0D0p` on the VRX Pro); `app/audio.c` feeds it 48 kHz 16-bit stereo silence through the kernel's PCM
   interface (no ALSA library). NULL, or `AA_AUDIO=none`, leaves it closed; a missing or busy device is one log line.

## Recording and playback (optional)

`app/dvr.c` is built in when `make` is given MPP's headers and library (`MPP_INC`, `MPP_LIB`); without them the
application is static and has no DVR (the menu then hides the recordings row). What it needs on the board:

| Needs | Why | VRX Pro |
|---|---|---|
| Rockchip MPP (`librockchip_mpp.so.1`) with an H.264 encoder and decoder | hardware encoding at 640 x 480, 60 pictures a second, and decoding | RK3568 VEPU540 / VDPU, fpvOS's MPP |
| The MPP encoder settings `prep:colorspace`, `prep:colorprim`, `prep:colortrc`, `prep:range` | the colour description in the stream; an older MPP that lacks them still records, the file's `colr` box then carries it alone | present |
| Optional: Rockchip RGA with `librga.so.2` (im2d API with buffer handles: `importbuffer_fd`, `wrapbuffer_handle_t`, `improcess`) | scales each field in hardware; without it the CPU does it (5.5 ms a picture on a 2 GHz A55, which the receiver cannot spare at 60 a second) | RGA2-Enhance, librga 1.10.0 |
| DMA buffers the RGA can map in one piece | this kernel's RGA refuses ordinary memory; the queue and the encoder's picture come from MPP's DRM allocator | fine with `MPP_BUFFER_TYPE_DRM` |
| A card with a filesystem that takes files over 4 GB | exFAT; on FAT32 a recording stops (cleanly, as with a full card) at 4 GB, about 90 minutes at 6 Mbit/s (less with snow, which fills the 1.5x VBR ceiling) | exFAT on `/media/dvr` |
| The board file's `dvr_path` | where the recordings go | `/media/dvr` |

The recorder and player threads run in the idle scheduling class; on a board with more CPU to spare that is still
the right choice. If a board's RGA takes ordinary memory, nothing changes: DMA buffers work everywhere. Move the
memory card's, the RGA's and the codec's interrupts off the core of the tracking thread (on fpvOS the mode switch
does it). `librga`'s `rga_buffer_t` is declared in `dvr.c` itself (the library is looked up at run time, no headers
needed); a librga whose struct grew by more than 128 bytes past API 1.10 would need that declaration updated.

## Constants measured on one unit (check them on another)

All in `engine/ardsp.c` / `engine/frame_v3.inc` unless noted:

| Constant | Value | How it was found |
|---|---|---|
| I/Q imbalance of the sample tap | I 3.6 % larger, 4.2 degrees off quadrature; tracked while running | statistics of the raw samples |
| Hue and saturation against brightness (`tr_s`, `tg`) | a table over the frequency offset from the LO | block-by-block comparison with a reference receiver; used relative to the burst's level (`docs/COLOUR.md`) |
| Colour turn at the burst's level (`ARDSP_BURSTCAL`) | +15 degrees | provisional, from 0.1.0's tuned look; measure with an LO sweep or colour bars (`docs/COLOUR.md`) |
| LO offset | 3 MHz below the channel (`aa_config_t.lo_offset_khz`) | best picture; the receiver has a notch at its LO |
| Gain value range and step | about 1.05 dB per count, usable 20 .. 60 | amplitude against setting |
| Radio timing: one register read = 46 CPU cycles at 400 MHz, 22.4 MS/s native sample rate | exact | cycle-counter stamps in the stream |
| Search: fixed gain 46, 60 ms per channel, noise floor amplitude about 2 | `engine/aa_engine.c` | bench |

## Checking a port

- `analogascention -n -v` runs without a display and prints one status line per second: `LOCK`, lost frames, dropped
  blocks, sync share, C/N, the share of frames from receive chain B. (Without `-v` it prints only start-up, lock
  acquired / lost, settings and recordings, and errors.)
- The test hooks below are files in `/tmp` that the receiver looks for only when started with `AA_DEBUG_HOOKS=1`.
- `make tools` builds `rxfile`, which replays a raw recording of the stream on a PC; a recording is made by writing a
  frame count to `/tmp/analogascention-rec` while the receiver runs.
- The menu can be looked at without a screen: `/tmp/analogascention-cmd` with `osddump`, and
  `/tmp/analogascention-snap`, write the menu layer and the picture buffer to files.
