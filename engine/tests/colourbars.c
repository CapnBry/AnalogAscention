// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The colour decoder against the standard (make colourtest). 75 % colour bars are made as the demodulator's workers
// would hand them over - grid samples at 8.4 MS/s: the demodulated frequency (sync tip highest, 40 IRE = 1.9 MHz) and
// the complex chroma against the receiver's absolute-time subcarrier reference - with the camera's subcarrier off by
// some Hz against the receiver's clock, NTSC with and without setup, and PAL with its V switch. They go through the
// tracker (ardsp_push_block) in the STANDARD mode with the device calibration off (the level table and the burst-level
// turn are this receiver's, not in a synthetic signal), and the fields that come out are measured bar by bar against
// full-range BT.601: luma within 1 level, hue within 1 degree, saturation within 2 %, no colour on the white bar.
// Then the PICTURE adjustments on the NTSC bars (brightness, contrast, saturation, hue up to 180 degrees, gamma, White
// level, colour temperature and tint), each against what it is defined to do to the standard values.
//   colourbars              all cases, exit status 0 when every one passes
//   colourbars NTSC|PAL DF SETUP [MODE [BLACK]]   one case, bar by bar (MODE 2: LEGACY, for comparison, not checked; BLACK -1, 0, 75)
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ardsp.h"

static const double bars[7][3] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0}, {.75, 0, .75}, {.75, 0, 0}, {0, 0, .75}};
static const char *const names[7] = {"white", "yellow", "cyan", "green", "magenta", "red", "blue"};

typedef struct { int pal, fields_seen, measured; double y[7], h[7], s[7]; } meas_t;
static meas_t M; static ardsp_t *gd;
// the adjustments of a case (neutral: 0, 100, 100, 0, 100, 100, 0, 0) and what they do to the standard bar values:
// luma t (0..255 from black to 100 IRE) -> ((255 (t kw / 255)^(100 / gamma)) contrast + brightness, colour x
// saturation contrast kw, turned by the hue, + the Cb / Cr offsets (ardsp.h)
typedef struct { int bri, con, sat, hue, gam, white, temp, tint; } adj_t;
static adj_t A = {0, 100, 100, 0, 100, 100, 0, 0};
static double kw_(double setup) { return (100.0 - setup) / (A.white - setup); }
static double exp_y(double t, double setup) { return 255 * pow(t * kw_(setup) / 255, 100.0 / A.gam) * A.con / 100 + A.bri; }
static double off_u(void) { return 0.30 * A.temp + 0.20 * A.tint; }
static double off_v(void) { return -0.26 * A.temp + 0.25 * A.tint; }
static double setup_now;
// The radio's line pauses (samples missing), as the stream has them: 0 none; 1 PER LINE / hold B in PAL (48 cycles a
// read, 730-cycle lattice: 2.75 .. 6.55 us after the sync edge on every line, the burst's first two thirds gone);
// 2 chain A (46 cycles: 2.25 .. 5.25 us, and on two lines of each six, the USB frame's gap, the whole burst gone)
static int pauses;

static void on_field(void *u, const uint8_t *luma, int lines, int pal_, double line_us, int parity, uint64_t no) {
    (void)u; (void)line_us; (void)parity; (void)no; (void)pal_;
    if (++M.fields_seen < 40) return;                                  // (lock, levels, burst loop and window settled)
    const uint8_t *ch = ardsp_field_chroma(gd);
    const int pal = M.pal, r0 = pal ? 60 : 50, r1 = pal ? 250 : 200;
    // the decoder shows 52.6 us from 9.0 us after the line start (PAL 52.0 from 10.1); the bars run b0 .. b0 + 7 bw
    const double a0 = pal ? 10.1 : 9.0, wd = pal ? 52.0 : 52.6, b0 = pal ? 10.5 : 10.9, bw = ((pal ? 62.5 : 62.0) - b0) / 7;
    for (int k = 0; k < 7; k++) {
        const int x0 = (int)(720.0 * (b0 + (k + 0.25) * bw - a0) / wd) & ~1, x1 = (int)(720.0 * (b0 + (k + 0.75) * bw - a0) / wd);
        double sy = 0, su = 0, sv = 0; int n = 0;
        for (int r = r0; r < r1 && r < lines; r += 2)
            for (int x = x0; x < x1; x += 2) { sy += luma[r * 720 + x]; su += ch[r * 720 + x] - 128.0; sv += ch[r * 720 + x + 1] - 128.0; n++; }
        sy /= n; su = su / n - off_u(); sv = sv / n - off_v();
        const double R = bars[k][0], G = bars[k][1], B = bars[k][2], y = .299 * R + .587 * G + .114 * B;
        const double ty = exp_y(255 * y, pal ? 0 : setup_now), tu0 = 255 * (B - y) / 1.772, tv0 = 255 * (R - y) / 1.402;
        // (the hue turns the subcarrier's phase: U and V, which Cb and Cr scale differently - the expected Cb, Cr are
        // the standard ones turned in U, V by the hue, from U towards V)
        const double hr = A.hue * M_PI / 180, U0 = tu0 * 1.772 * 0.492111, V0 = tv0 * 1.402 * 0.877283;
        const double tu = (U0 * cos(hr) - V0 * sin(hr)) / (1.772 * 0.492111), tv = (U0 * sin(hr) + V0 * cos(hr)) / (1.402 * 0.877283);
        M.y[k] += sy - ty;
        if (k) { M.h[k] += atan2(sv * tu - su * tv, su * tu + sv * tv) * 180 / M_PI; M.s[k] += hypot(su, sv) / hypot(tu, tv); }
        else M.h[k] += hypot(su, sv);                                  // (white: its chroma, levels)
    }
    M.measured++;
}

// one case: returns the number of bars out of tolerance (-1: nothing measured); prints the bars when verbose
static int run(int pal, double dfhz, double setup, int mode, int black, int fields, int verbose) {
    memset(&M, 0, sizeof M); M.pal = pal;
    const double fs = 8.4e6, H = pal ? 64e-6 : 1.0 / (4.5e6 / 286);   // line period
    const int half_lines = pal ? 1250 : 1050;                          // half-lines per frame
    const double g = 1.9, B0 = -1.09;                                  // sync height and blanking (MHz, sync tip highest)
    const double kv = pal ? g / (300.0 / 7.0) : g / 40.0;              // MHz per % of white (PAL: sync = 300 of 700 mV)
    const double bp = pal ? 150.0 / 7.0 : 20.0;                        // burst amplitude, % of white
    const double sc = pal ? 1.0 : (100.0 - setup) / 100.0;             // NTSC-M scales the signal above the setup
    const double tsync = 4.7e-6, teq = 2.3e-6, tbroad = H / 2 - 4.7e-6;
    const double act0 = pal ? 10.5e-6 : 10.9e-6, act1 = pal ? 62.5e-6 : 62.0e-6, bur0 = pal ? 5.6e-6 : 5.3e-6, bur1 = pal ? 7.85e-6 : 7.8e-6;
    gd = ardsp_new(fs, on_field, NULL, NULL);
    if (!gd) return -1;
    ardsp_set_standard(gd, pal ? 2 : 1);
    const ardsp_picture_t p = {mode, black, A.bri, A.con, A.sat, A.hue, A.gam, 1, A.white, A.temp, A.tint, 0};
    setup_now = black < 0 ? (pal ? 0 : 7.5) : black / 10.0;             // (black: the Black level setting, -1 AUTO)
    ardsp_set_picture(gd, &p);
    static ardsp_smp_t blk[4096];
    const double frame = half_lines * H / 2, total = fields * frame / 2;
    long long k = 0; int nb = 0; unsigned seed = 1;
    for (double t = 0; t < total; t = (double)(++k) / fs) {
        const double tf = fmod(t, frame), tl = fmod(tf, H); const int h = (int)(tf / (H / 2)), line = h / 2; const double th = tf - h * (H / 2);
        // the vertical interval: a pulse at every half-line (equalising, broad); elsewhere a line sync every line
        const int v1 = pal ? h < 15 : h < 18, v2 = pal ? (h >= 625 && h < 640) : (h >= 525 && h < 543);
        const int broad = pal ? (h >= 5 && h < 10) || (h >= 630 && h < 635) : (h >= 6 && h < 12) || (h >= 531 && h < 537);
        double v = B0, cr = 0, ci = 0;
        if (v1 || v2) { if (th < (broad ? tbroad : teq)) v = B0 + g; }
        else if ((h & 1) == 0 || tl >= H / 2) {
            if (tl < tsync) v = B0 + g;
            else {
                const int hf = pal ? (h < 625 ? h : h - 625) : (h < 525 ? h : h - 525);
                const int picline = hf >= (pal ? 46 : 42) && hf < (pal ? 620 : 520);
                const int s = pal ? ((line & 1) ? -1 : 1) : 1;            // PAL: the V switch, line by line
                double U = 0, V = 0, Y = 0;
                if (tl >= bur0 && tl < bur1) { U = -bp * (pal ? M_SQRT1_2 : 1.0); V = pal ? s * bp * M_SQRT1_2 : 0; }
                else if (picline && tl >= act0 && tl < act1) {
                    const int b = (int)((tl - act0) / (act1 - act0) * 7); const double R = bars[b][0], G = bars[b][1], B = bars[b][2];
                    const double y = .299 * R + .587 * G + .114 * B;
                    Y = (pal ? 0 : setup) + sc * 100 * y; U = sc * 100 * 0.492111 * (B - y); V = s * sc * 100 * 0.877283 * (R - y);
                }
                v = B0 - kv * Y;
                // the chroma C(t) = U sin(wt) + V cos(wt) = Re((V - jU) e^(jwt)); the workers see it turned over (sync
                // highest) through a high-pass with a gain of 1.234 and halve it in the product with the reference,
                // which turns at the nominal subcarrier: -0.617 k (V - jU) e^(j 2 pi DF t)
                const double a = 2 * M_PI * dfhz * t, ca = cos(a), sa = sin(a);
                cr = -0.617 * kv * (V * ca + U * sa); ci = -0.617 * kv * (V * sa - U * ca);
            }
        }
        seed = seed * 1103515245u + 12345u;
        const double noise = ((seed >> 16) & 0x7fff) / 32768.0 - 0.5;    // (a little noise: the level tests want some)
        ardsp_smp_t *o = &blk[nb++];
        o->vt = o->vv = ardsp_qv((float)(v + 0.02 * noise)); o->cu = ardsp_qc((float)cr); o->cv = ardsp_qc((float)ci); o->ok = 1; o->pc = 0;
        if (pauses) {
            const long long ln = (long long)(t / H); const int l6 = (int)(ln % 6); const double us_ = tl * 1e6;
            const double p0 = pauses == 1 ? 2.75 : l6 == 5 ? 2.75 : 2.25, p1 = pauses == 1 ? 6.55 : l6 == 4 ? 8.25 : l6 == 5 ? 7.25 : 5.25;
            if (us_ >= p0 && us_ < p1) { o->ok = 0; o->vt = o->vv = 0; o->cu = o->cv = 0; }
        }
        if (nb == 4096) { ardsp_push_block(gd, blk, nb); nb = 0; }
    }
    if (nb) ardsp_push_block(gd, blk, nb);
    ardsp_colour_t c; ardsp_colour_info(gd, &c);
    ardsp_free(gd); gd = NULL;
    if (!M.measured) { printf("%s, subcarrier %+.0f Hz, setup %.1f: no field measured\n", pal ? "PAL " : "NTSC", dfhz, setup); return -1; }
    int bad = 0; double mh = 0, ms = 0, my = 0;
    const double ks = A.sat / 100.0 * A.con / 100.0 * kw_(pal ? 0 : setup_now);    // (the colour's expected gain)
    for (int b = 0; b < 7; b++) {
        const double y = M.y[b] / M.measured, hh = M.h[b] / M.measured, s = M.s[b] / M.measured / ks;
        const double dh = hh;                                            // (against the turned target)
        if (b == 0) bad += fabs(y) > 1.0 || hh > 1.0;
        else { bad += fabs(y) > 1.0 || fabs(dh) > 1.0 || fabs(s - 1) > 0.02; mh += hh / 6; ms += s / 6; }
        my += y / 7;
        if (verbose) {
            if (!b) printf("  %-8s Y %+5.1f   colour of white %.1f levels\n", names[b], y, hh);
            else printf("  %-8s Y %+5.1f   hue %+6.1f deg   saturation %.3f\n", names[b], y, hh, s);
        }
    }
    printf("%s, subcarrier %+5.0f Hz, setup %3.1f IRE (Black level %s), %s%s: %3d fields; burst loop %s at %+.1f Hz, burst window %.2f..%.2f us; "
           "luma %+.1f, hue %+.1f deg, saturation %.3f: %s\n", pal ? "PAL " : "NTSC", dfhz, setup, black < 0 ? "AUTO" : black ? "7.5" : "0", mode == 2 ? "LEGACY  " : "STANDARD",
           pauses == 1 ? ", line pause to 6.55 us" : pauses == 2 ? ", 46-cycle pauses" : "",
           M.measured, c.locked ? "locked" : "off", c.sc_hz, c.win0_us, c.win1_us, my, mh, ms, mode == 2 ? "(not checked)" : bad ? "FAIL" : "ok");
    return bad;
}

int main(int argc, char **argv) {
    // the decoder's own maths only: no level table, no burst-level turn (the device calibration)
    setenv("ARDSP_NOCLUT", "1", 1); setenv("ARDSP_BURSTCAL", "0", 1); setenv("ARDSP_SWEEP", "1", 1);
    if (getenv("CB_PAUSES")) pauses = atoi(getenv("CB_PAUSES"));       // (one case with the radio's pauses: CB_PAUSES=1 or 2)
    if (argc >= 4) return run(!strcmp(argv[1], "PAL"), atof(argv[2]), atof(argv[3]), argc > 4 ? atoi(argv[4]) : 0, argc > 5 ? atoi(argv[5]) : -1, 120, 1) != 0;
    // cases: the camera's subcarrier 0, +78 (the camera of the recordings), +-300 Hz (+-84 ppm) off the receiver's;
    // NTSC with setup and the Black level AUTO; NTSC without setup and the Black level 0 IRE; PAL at 0 and +200 Hz;
    // PAL with the radio's line pauses (PER LINE's; chain A's with the USB frame's gaps)
    static const struct { int pal; double df, setup; int black, pauses; } cs[] = {{0, 0, 7.5, -1, 0}, {0, 78, 7.5, -1, 0}, {0, 300, 7.5, -1, 0},
        {0, -300, 7.5, -1, 0}, {0, 0, 0, 0, 0}, {1, 0, 0, -1, 0}, {1, 200, 0, -1, 0}, {1, 80, 0, -1, 1}, {1, -150, 0, -1, 2}};
    int fails = 0;
    for (unsigned i = 0; i < sizeof cs / sizeof cs[0]; i++) { pauses = cs[i].pauses; fails += run(cs[i].pal, cs[i].df, cs[i].setup, 0, cs[i].black, 120, 0) != 0; }
    pauses = 0;
    // the adjustments (NTSC, setup 7.5, the subcarrier 78 Hz off; luma checked after them, colour as gain and turn
    // against the expected ones, the Cb / Cr offsets taken off first; the bars stay inside 0..255 after each)
    static const adj_t as[] = {{40, 100, 100, 0, 100, 100, 0, 0}, {-20, 120, 100, 0, 100, 100, 0, 0}, {0, 100, 50, 0, 100, 100, 0, 0},
                               {0, 100, 130, 0, 100, 100, 0, 0}, {0, 100, 100, 45, 100, 100, 0, 0}, {0, 100, 100, -135, 100, 100, 0, 0},
                               {0, 100, 100, 180, 100, 100, 0, 0}, {0, 100, 100, 0, 200, 100, 0, 0}, {0, 100, 100, 0, 50, 100, 0, 0},
                               {0, 100, 100, 0, 100, 130, 0, 0}, {0, 100, 100, 0, 100, 90, 0, 0}, {0, 100, 100, 0, 100, 100, 40, -30},
                               {0, 100, 100, 0, 100, 100, -50, 50}};
    const int na = (int)(sizeof as / sizeof as[0]);
    for (int i = 0; i < na; i++) {
        A = as[i];
        printf("  adjust: brightness %+d contrast %d %% saturation %d %% hue %+d gamma %.2f white %d IRE temp %+d tint %+d\n    ", A.bri, A.con, A.sat, A.hue, A.gam / 100.0, A.white, A.temp, A.tint);
        fails += run(0, 78, 7.5, 0, -1, 120, 0) != 0;
    }
    printf("%d of %d cases failed\n", fails, (int)(sizeof cs / sizeof cs[0]) + na);
    return fails != 0;
}
