# Picture and colour

How the receiver turns the composite signal into the picture's luma and colour. The default is the TV standard and
nothing else: no number in it comes from a particular camera or another receiver. On top of it the PICTURE tab
adjusts everything colour-related, keeps three presets and offers a goggle-like look. Code: `engine/ardsp.c` (`pic_apply`, `burst_lock`,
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
  switch a flip-flop, its phase voted by the bursts; U from the sum of two lines, V from their difference (phase
  errors become a small loss of saturation; no hue); the chroma's image taken out (below). Colour killer: no burst
  followed, or one that does not hold its phase.
- `make colourtest` checks all of this against synthetic 75 % colour bars (NTSC with and without setup, PAL; the
  subcarrier off by up to 300 Hz; PAL also with the radio's line pauses, PER LINE's and chain A's with the USB
  frame's gaps): luma, hue within 1 degree, saturation within 2 %.

### PAL (2026-12-03)

Until then PAL colour was checked on synthetic bars only, which go straight into the tracker. With a real PAL camera
three things went wrong; each is fixed in the decoder (NTSC output byte for byte as before: all 142 NTSC stream recordings
under sessions/ on x86, three of them also with the box's aarch64 build under qemu):

- **Black and white in PER LINE and hold B.** Those loops read every 48 cycles on a 730-cycle lattice; a PAL line
  (25600 cycles) leaves 50 over, and the line pause runs a lattice step longer, to about 6.5 us after the sync edge
  (from the stamps: NTSC's pauses of E1, the old image's of X1). The burst window (5.75 .. 7.1 us) then has fewer
  than 6 samples on every line, no burst is ever taken and the colour killer keeps the picture grey, while the
  status still shows the burst numbers of the last burst it took. Now, when the window comes short, the valid
  samples of the burst's whole extent (5.9 .. 7.7 us) count: colour with pauses ending up to 7.0 us (emulated on
  the recordings X1, XL1, S1: no colour before, the same colour as without the pause after).
- **The V switch.** It was taken from each line's own burst, and a line without a burst sample (two lines in six
  with chain A: the USB frame's own gap) kept the line before's: V inverted on a third of the lines, red for green
  in bands two rows high (27 - 34 % of the lines of X1 rf / XL1 cf / S1 f1 had the wrong switch). Now a flip-flop
  inverts it every line; the bursts only vote on its phase (seven lines against it flip it).
- **The subcarrier's image.** A step's high-passed value is h = Re(C e^(j theta)), so a chroma box of w steps
  measures S = (w C + Q C*) / 2 with Q = sum e^(-2j theta). For NTSC |Q| / w is 0.2 - 0.3 (2 fsc lands 1.5 MHz from
  the read rate); for PAL 2 fsc = 8.87 MHz lands 0.17 MHz from 8.7 MHz reads: |Q| / w 0.89 at 46 cycles, 0.5 - 0.66 at
  48. Each box then saw one direction of the colour only, turning with the reads' phase against the subcarrier: the
  burst's length swung 0.1 .. 0.8 down a field and the loop's subcarrier came out anywhere from -4 to +123 Hz on
  recordings of the same camera. Now C / 2 = (w S - Q S*) / (w^2 - |Q|^2), |Q| / w capped at 0.8 (the weak
  direction's noise grows as 1 / (1 - |Q| / w); at C/N 13 dB 0.8 adds 20 % chroma noise, 0.9 would add 75 %); the
  loop now finds +76 .. +91 Hz on every recording. The box's four-at-once NEON evaluation is left out in PAL.
- Result, X1 rf (20 fields, a still scene; hue = atan2(Cr, Cb)): the orange wing hue 138 -> 122 deg, saturation
  52 -> 88 (the owner's reference receiver, same camera: 129 deg, 107), field-to-field sd 8.6 -> 4.1; white ceiling
  3.4 -> 1.4 levels of colour.

`ARDSP_PALCOL` (environment, default 7): bit 1 the flip-flop, bit 2 the burst beside the pause, bit 4 the image;
0 is the decode before.

Not in the default (environment, for experts and old recordings): `ARDSP_CLUT=1` the colour-against-brightness table
(`tr_s` / `tg`: its shape was fitted against captures of one camera; it may describe the receiver's LO notch, which
only colour bars can show); `ARDSP_BURSTCAL=deg` a turn of the colour at the burst's level (0); `ARDSP_WKNEE=K` the
highlight knee by hand; `ARDSP_PICMODE=2` version 0.1.0's look (tuned by eye against one receiver and one camera),
for comparing old recordings - the menu then still adjusts it.

## The PICTURE tab

All of it is done in the decoder: the luma curve is the table every pixel already goes through, the colour's gains,
hue and Cb / Cr offsets are per-line constants made when a setting changes. Nothing adds a line or a field of delay,
and recordings get it too. The HDMI connector's own controls are set to neutral at start. With every row at its
default the output is byte for byte that of 0.1.0-beta3 (`ls12`, `ls8`, `ls9`, x86 and the box's aarch64 build).

| Row | Values | Default | Step (LEFT / RIGHT, held key) |
|---|---|---|---|
| Brightness | -100 .. +100 levels added | 0 | 1 (10) |
| Contrast | 0 .. 300 %: gain around black, luma and colour | 100 % | 5 (25) |
| Saturation | 0 .. 400 % (0 = black and white) | 100 % | 5 (25) |
| Hue | -180 .. +180 degrees, NTSC only (hidden with a PAL picture) | 0 | 1 (15) |
| Gamma | 0.30 .. 3.00: out = in^(1 / gamma) between black and white (above 1 lighter mid-tones) | 1.00 | 0.05 (0.25) |
| Black level | AUTO (NTSC 7.5 IRE, PAL 0), or -5.0 .. +20.0 IRE | AUTO | 0.5 (2.5) |
| White level | 50 .. 150 IRE: the signal level shown as white; luma and colour scaled with it, highlights roll off above it | 100 IRE | 1 (10) |
| Highlights | CUT AT 100, ROLL OFF, STRONG | ROLL OFF | |
| Colour temp | -50 (amber) .. +50 (blue): a Cb / Cr offset | 0 | 1 (10) |
| Tint | -50 (green) .. +50 (magenta): a Cb / Cr offset | 0 | 1 (10) |
| Level colour fix | OFF / ON, NTSC only (below) | OFF | |
| Sharpness | OFF, LOW, MEDIUM, HIGH, PEAK 1 .. 4: the luma filter's gain at 2 MHz 0.70 / 0.78 / 0.85 / 1.0 / 1.15 / 1.3 / 1.45 / 1.6 | MEDIUM | |
| Noise reduction, Colour | as before | ON, ON | |
| SCREEN: Aspect, Mirror, Flip, Negative | as before | | |
| SCREEN: Field display | STEADY OSD / STEADY PICTURE (below) | STEADY OSD | |
| PRESETS: Preset slot | 1, 2, 3 | 1 | |
| Save to slot / Load slot | the fourteen rows Brightness .. Colour into / from the chosen slot | | |
| Goggle look | the rows Brightness .. Colour set to a measured goggle-like look (below) | | |
| Reset picture | every row back to its default; the slots stay | | |

Keys while a number is edited: UP / DOWN one step, LEFT / RIGHT the big step (to the next multiple of it), and a held
UP / DOWN goes over to the big step after five repeats (the receiver repeats a held arrow every 140 ms after 450 ms).

- **Colour temp / Tint** add a constant to Cb and Cr (cooler: Cb : Cr = 0.30 : -0.26 levels per step; magenta 0.20 :
  0.25), as the decoder chips' Cb / Cr offset registers do: dark parts take the tint too. Colour OFF and the colour
  killer stay neutral.
- **Level colour fix** turns on the level table (`ARDSP_CLUT=1` before): the colour's gain and turn against the
  instantaneous frequency. The receiver's radio has a notch at its LO; where the FM carrier sits 3.58 MHz from it, one
  of the subcarrier's sidebands falls into the notch, so the colour of bright parts loses up to half its strength
  and turns (pink instead of cream or yellow). The table was fitted in 0.1.0 against a reference receiver; a tester's
  side-by-side recording against an ImmersionRC rapidFIRE and an RX5808 EVO (2026-11-30, another camera and VTX)
  shows the same effect at the same size: the colour of one surface turning by 50 - 60 degrees and losing up to 2.3x
  of its strength from the mid-tones to the bright parts, which both other receivers do not show. Default OFF until it
  is confirmed on the HDMI capture (`scripts/colour_box_test.py`, research tree). It is indexed by frequency, so it
  follows any VTX deviation. Cost: one table look-up and a complex multiply per 4-pixel colour cell, in the colour
  loop that has it anyway (the LEGACY path).
- **Goggle look** (PRESETS): Level colour fix ON, Saturation 115 %, Sharpness HIGH, White level 110 IRE, Gamma 0.95,
  the rest at the standard. From the same comparison: the other receivers' edges 270 - 290 ns (ours at MEDIUM 330),
  their bright parts not blown out, their mid-tones a little darker, their colour 1.0 - 1.2x ours where our colour is
  not affected by the notch. A starting point, not a measurement of the screen: Reset picture goes back.
- **Field display**: STEADY OSD (default) shows both fields on the same rows: a flight controller's OSD, written on the
  same line numbers in both fields, stays still, while a true-interlace camera's picture moves by half a row from field
  to field. STEADY PICTURE (bob, as a CRT or a goggle shows them) puts each field at its own height: the camera's
  picture stays still and such an OSD moves by half a row. The field with the odd line count (NTSC 263, PAL 313) is
  the lower one (a synthetic signal whose picture is the beam's height, through the decoder: 0.50 rows, both
  standards; the camera of `ls8` / `ls9` / `ls12` sends its two fields only 0.1 row apart, in the same direction, so
  with it the setting makes little difference). Each row is blended with the row above it (1 : 3 for the odd field,
  3 : 1 for the even one) in the copy that places it anyway, in both display modes (in LOWEST DELAY the field's
  parity is taken from the field before, the fields alternate). Recordings keep both fields on the same rows.

Settings file (`settings_version: 4`): `brightness_levels`, `contrast_pct`, `saturation_pct`, `hue_deg`, `gamma`
(hundredths), `black_level` (`-99` AUTO, else tenths of IRE), `white_level_ire`, `highlights`, `colour_temp`, `tint`,
`level_colour_fix`, `field_display`, `picture_slot`, and per used slot `slotN_used: 1` with `slotN_<key>` for each of
the fourteen. A file of 0.1.0 loads with everything kept except its picture adjustments; version 2 has its
adjustments converted to these units; version 3 (0.1.0-beta3) is taken over as it is, except `gamma` (-5 .. +5, the
exponent 2^(-g/10): to 2^(g/10) in hundredths, steps of 0.05) and `black_level` -1 (AUTO), in the slots too.

## Measuring on the box

- `rxfile` on a raw recording prints the decoder's view with `RX_COLINFO=1` (subcarrier offset, burst against the
  sync, burst window, black level); the status line (`-v`) has `sc` and `cg` after `burst`.
- `scripts/colour_box_test.py` (research tree): each control across its whole range, the HDMI output captured at
  each step (contact sheets); the Level colour fix as hue against brightness, OFF and ON; Field display as the OSD's
  and the picture's movement from frame to frame; a menu round trip with the presets and the Goggle look.
- Against the standard: colour bars into the VTX (a Raspberry Pi's composite output, a CVBS test generator), the
  receiver's snapshot of its own buffer (`/tmp/analogascention-snap`), `tools/vectorscope.py SNAP.nv12 OUT.png --bars`.

## The HDMI output's range

The picture leaves the plane as full-range RGB. A screen that takes it for limited range (16..235: the default
CEA-861 assumes for TV timings such as 720p and 1080p unless the AVI InfoFrame says otherwise) stretches it: blacks
crushed, whites blown out, colours and contrast x 1.16. The capture stick did exactly that in session 14 (1.15 x - 11).
To be checked with a monitor (its HDMI range / black level setting) and the connector's `quant_range` (`AA_QUANT`).
