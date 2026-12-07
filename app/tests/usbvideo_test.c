// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// USB video's picture conversion (app/usbvideo.c, usbvideo_convert) on synthetic fields: the levels (full range in,
// limited range out), the geometry (a bar stays where it is, NTSC 240 and PAL 286 rows fill all 480), mirror and
// flip, and its time per picture on this machine.
#include "../usbvideo.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint8_t Y[720 * 288], C[720 * 144], out[UV_W * 2 * UV_H], tmp[UV_W * 2 * 290];
static int oy(int x, int r) { return out[r * UV_W * 2 + 2 * x]; }
static int oc(int x, int r) { return out[r * UV_W * 2 + 2 * x + 1]; }

int main(void) {
    // flat levels
    const int lv[][3] = {{0, 128, 128}, {255, 255, 0}, {128, 0, 255}};
    for (size_t i = 0; i < sizeof lv / sizeof lv[0]; i++) {
        memset(Y, lv[i][0], sizeof Y);
        for (int k = 0; k < 720 * 144; k += 2) { C[k] = (uint8_t)lv[i][1]; C[k + 1] = (uint8_t)lv[i][2]; }
        usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, 240, 0, 0, tmp);
        const int ey = 16 + ((lv[i][0] * 220 + 128) >> 8), eb = 16 + ((lv[i][1] * 224 + 128) >> 8), er = 16 + ((lv[i][2] * 224 + 128) >> 8);
        int bad = 0;
        for (int r = 0; r < UV_H; r++) for (int x = 0; x < UV_W; x++) bad += oy(x, r) != ey || oc(x, r) != (x & 1 ? er : eb);
        CHECK(!bad, "flat Y %d Cb %d Cr %d: %d samples off (want %d %d %d)", lv[i][0], lv[i][1], lv[i][2], bad, ey, eb, er);
    }
    memset(Y, 255, sizeof Y); usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, 240, 0, 0, tmp);
    CHECK(oy(5, 5) == 235, "white is 235 (%d)", oy(5, 5));
    memset(Y, 0, sizeof Y); usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, 240, 0, 0, tmp);
    CHECK(oy(5, 5) == 16, "black is 16 (%d)", oy(5, 5));

    // a white box: field columns 360..449, rows 60..119 (NTSC, 240 rows): out columns 320..399, rows 120..239
    for (int pal = 0; pal < 2; pal++) {
        const int rows = pal ? 286 : 240;
        memset(Y, 0, sizeof Y); memset(C, 128, sizeof C);
        const int r0 = rows / 4, r1 = rows / 2;
        for (int r = r0; r < r1; r++) memset(Y + r * 720 + 360, 255, 90);
        for (int m = 0; m < 4; m++) {
            const int mir = m & 1, flp = m >> 1;
            usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, rows, mir, flp, tmp);
            int x = 360, y = 180;                                       // inside, well away from the edges
            if (mir) x = UV_W - 1 - x;
            if (flp) y = UV_H - 1 - y;
            int xo = 100, yo = 60;
            if (mir) xo = UV_W - 1 - xo;
            if (flp) yo = UV_H - 1 - yo;
            CHECK(oy(x, y) == 235 && oy(xo, yo) == 16, "%s box, mirror %d flip %d: inside %d (235), outside %d (16)", pal ? "PAL" : "NTSC", mir, flp, oy(x, y), oy(xo, yo));
            // the top edge of the box: field row r0 -> out row r0 * 480 / rows (+- 1)
            int top = -1; for (int r = 0; r < UV_H; r++) { const int rr = flp ? UV_H - 1 - r : r; if (oy(x, rr) > 125) { top = r; break; } }
            const int want = r0 * UV_H / rows;
            CHECK(top >= want - 1 && top <= want + 1, "%s, mirror %d flip %d: the box's top at row %d (want %d)", pal ? "PAL" : "NTSC", mir, flp, top, want);
        }
        // the picture fills every row (no row left unwritten): a ramp down the field ends near the bottom
        for (int r = 0; r < rows; r++) memset(Y + r * 720, r * 255 / (rows - 1), 720);
        usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, rows, 0, 0, tmp);
        CHECK(oy(10, 0) <= 18 && oy(10, UV_H - 1) >= 233, "%s ramp: first row %d, last row %d", pal ? "PAL" : "NTSC", oy(10, 0), oy(10, UV_H - 1));
        int mono = 1; for (int r = 1; r < UV_H; r++) mono &= oy(10, r) >= oy(10, r - 1);
        CHECK(mono, "%s ramp: rows in order", pal ? "PAL" : "NTSC");
    }
    (void)oc;
    // NV12 (the JPEG encoder's input): full range kept, chroma rows at half height, the box in place, flip
    {
        static uint8_t ny[UV_W * UV_H], nuv[UV_W * UV_H / 2];
        memset(Y, 200, sizeof Y); for (int k = 0; k < 720 * 144; k += 2) { C[k] = 90; C[k + 1] = 170; }
        usbvideo_convert_nv12(ny, nuv, UV_W, Y, 720, C, 720, 240, 0, 0, tmp);
        int bad = 0; for (int i = 0; i < UV_W * UV_H; i++) bad += ny[i] != 200;
        for (int i = 0; i < UV_W * UV_H / 2; i++) bad += nuv[i] != (i & 1 ? 170 : 90);
        CHECK(!bad, "NV12 flat: %d samples off (full range kept)", bad);
        memset(Y, 0, sizeof Y); memset(C, 128, sizeof C);
        for (int r = 60; r < 120; r++) memset(Y + r * 720 + 360, 255, 90);
        for (int r = 30; r < 60; r++) for (int x = 360; x < 450; x += 2) C[r * 720 + x] = 250;    // its chroma rows (field rows 60..119)
        for (int flp = 0; flp < 2; flp++) {
            usbvideo_convert_nv12(ny, nuv, UV_W, Y, 720, C, 720, 240, 0, flp, tmp);
            const int yy = flp ? UV_H - 1 - 180 : 180, cy = yy / 2;
            CHECK(ny[yy * UV_W + 360] == 255 && ny[(flp ? UV_H - 1 - 60 : 60) * UV_W + 100] == 0, "NV12 box, flip %d: inside %d, outside %d", flp, ny[yy * UV_W + 360], ny[(flp ? UV_H - 1 - 60 : 60) * UV_W + 100]);
            CHECK(nuv[cy * UV_W + 360] == 250 && nuv[(flp ? UV_H / 2 - 1 - 30 : 30) * UV_W + 360] == 128, "NV12 box chroma, flip %d: inside %d, outside %d", flp, nuv[cy * UV_W + 360], nuv[(flp ? UV_H / 2 - 1 - 30 : 30) * UV_W + 360]);
        }
    }
    // time per picture (this machine; the box: usbvideo's log line)
    for (int i = 0; i < 720 * 288; i++) Y[i] = (uint8_t)(i * 7);
    const int n = 200; struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < n; i++) usbvideo_convert(out, UV_W * 2, Y, 720, C, 720, 240, i & 1, 0, tmp);
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("usbvideo_test: %.3f ms a picture here\n", ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / n);
    printf("usbvideo_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
