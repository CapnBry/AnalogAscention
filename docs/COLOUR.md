# Picture and colour

How the receiver turns the composite signal into the picture's luma and colour. The default is the TV standard and
nothing else: no number in it comes from a particular camera or another receiver. On top of it the PICTURE tab
adjusts everything colour-related, and keeps three presets. Code: `engine/ardsp.c` (`pic_apply`, `burst_lock`,
`emit_line_body`), the PICTURE tab (`ui/`), `app/main.c` (`ops_setting`).

## The standard decode (the default)

- **Black**: the back porch of every line (blanking, clamped per line) plus the setup. Black level AUTO: 7.5 IRE for
  NTSC (NTSC-M, SMPTE 170M), 0 for PAL; 0 IRE and 7.5 IRE by hand (NTSC-J and many cameras send none).
- **White**: 100 IRE (NTSC) / 700 mV (PAL) above blanking, from the measured sync height (40 IRE / 300 mV); black to
  white over 0..255, full range (the display plane is set to BT.601 full range).
- **Highlights** (above 100 IRE): FPV signals go there - cameras' highlights at 105 - 110 IRE, the flight controller's
  OSD lettering at 120 IRE (its chip's brightest white level) - and cut at 100 IRE all of it is one flat white. So by
  default the curve is straight up to 89 IRE and rolls off above (1 - e^-x, the slope continuous): 100 IRE at 245,
  110 IRE at 251, 120 IRE at 254 - white near the top with the super-whites still apart, the way studio coding keeps
  headroom above 100 IRE. Highlights CUT AT 100: straight, clipped; STRONG: 100 IRE at 227.
- **Colour**: phase and amplitude from the line's own burst. A second-order loop follows the burst's phase and its turn
  from line to line (against the receiver's clock a camera's subcarrier is always some ppm off, so the burst turns a
  little every line; a plain mean over lines lags behind it), and the reference follows that turn along the line too.
  The burst is measured on its plateau (the window follows the burst's envelope, at least 1 us wide). U and V =
  chroma / burst x the burst's amplitude (20 IRE; PAL 150 of 700 mV), scaled like the luma above the setup (SMPTE 170M
  scales all but the burst by 0.925), to Cb = (B - Y) / 1.772, Cr = (R - Y) / 1.402 at 255 per 100 %. PAL: the V
  switch of each line from the burst; U from the sum of two lines, V from their difference (phase errors become a
  small loss of saturation; no hue). Colour killer: no burst followed, or one that does not hold its phase.
- `make colourtest` checks all of this against synthetic 75 % colour bars (NTSC with and without setup, PAL; the
  subcarrier off by up to 300 Hz): luma, hue within 1 degree, saturation within 2 %.

Not in the default (environment, for experts and old recordings): `ARDSP_CLUT=1` the colour-against-brightness table
(`tr_s` / `tg`: its shape was fitted against captures of one camera; it may describe the receiver's LO notch, which
only colour bars can show); `ARDSP_BURSTCAL=deg` a turn of the colour at the burst's level (0); `ARDSP_WKNEE=K` the
highlight knee by hand; `ARDSP_PICMODE=2` version 0.1.0's look (tuned by eye against one receiver and one camera),
for comparing old recordings - the menu then still adjusts it.

## The PICTURE tab

All of it is done in the decoder: the luma curve is the table every pixel already goes through, the colour's gains and
hue are per-line constants made when a setting changes. Nothing costs anything per pixel or per line, nothing adds a
line or a field of delay, and recordings get it too. The HDMI connector's own controls are set to neutral at start.

| Row | Values | Default | Step |
|---|---|---|---|
| Brightness | -30 .. +30 levels | 0 | 5 |
| Contrast | 50 .. 150 % (luma and colour, around black) | 100 % | 10 |
| Saturation | 0 .. 200 % (0 = black and white) | 100 % | 10 |
| Hue | -30 .. +30 degrees, NTSC only (hidden with a PAL picture) | 0 | 5 |
| Gamma | -5 .. +5: the curve's exponent 2^(-g/10) between black and white | 0 | 1 |
| Black level | AUTO, 0 IRE, 7.5 IRE | AUTO | |
| Highlights | CUT AT 100, ROLL OFF, STRONG | ROLL OFF | |
| Sharpness, Noise reduction, Colour | as before | MEDIUM, ON, ON | |
| SCREEN: Aspect, Mirror, Flip, Negative | as before | | |
| PRESETS: Preset slot | 1, 2, 3 | 1 | |
| Save to slot / Load slot | the ten rows Brightness .. Colour into / from the chosen slot | | |
| Reset picture | every row back to its default; the slots stay | | |

Settings file (`settings_version: 3`): `brightness_levels`, `contrast_pct`, `saturation_pct`, `hue_deg`, `gamma`,
`black_level`, `highlights`, `picture_slot`, and per used slot `slotN_used: 1` with `slotN_<key>` for each of the ten.
A file of 0.1.0 loads with everything kept except its picture adjustments (they set the display hardware's controls
against a look tuned to one camera); a file of version 2 has its adjustments converted to these units and steps.

## Measuring on the box

- `rxfile` on a raw recording prints the decoder's view with `RX_COLINFO=1` (subcarrier offset, burst against the
  sync, burst window, black level); the status line (`-v`) has `sc` and `cg` after `burst`.
- `scripts/colour_box_test.py` (research tree): each control from its minimum to its maximum, the HDMI output captured
  at each step (contact sheets), and a preset round trip through the menu.
- Against the standard: colour bars into the VTX (a Raspberry Pi's composite output, a CVBS test generator), the
  receiver's snapshot of its own buffer (`/tmp/analogascention-snap`), `tools/vectorscope.py SNAP.nv12 OUT.png --bars`.

## The HDMI output's range

The picture leaves the plane as full-range RGB. A screen that takes it for limited range (16..235: the default
CEA-861 assumes for TV timings such as 720p and 1080p unless the AVI InfoFrame says otherwise) stretches it: blacks
crushed, whites blown out, colours and contrast x 1.16. The capture stick did exactly that in session 14 (1.15 x - 11).
To be checked with a monitor (its HDMI range / black level setting) and the connector's `quant_range` (`AA_QUANT`).
