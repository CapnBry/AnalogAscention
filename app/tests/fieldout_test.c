// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Field display (app/fieldout.c) on the PC.
//   fieldout_test                      synthetic fields (make apptest): NTSC with an interlaced camera and an OSD on
//                                      the same line numbers, PAL with a camera and an OSD that count lines from the
//                                      end of the vertical sync (as measured on the owner's), and a bar moving down;
//                                      each Field display mode's pictures measured: how far a still edge, the OSD and
//                                      the bar's comb move between consecutive pictures; exit status 0 when all pass
//   fieldout_test REC.bin OUTDIR [N]   a raw stream recording through the decoder (as build/rxfile) and every mode,
//                                      the planes as the receiver fills them written to OUTDIR (tools/field_jitter.py
//                                      measures them), and the time each mode takes per field on this machine
// Planes: OUTDIR/MODE_NNNN.pl = u32 rows, u32 vis, u32 odd, u32 lines, then rows x 720 luma. MODE: osd (STEADY OSD),
// pic (STEADY PICTURE), steady (STEADY), weave (STEADY without the fall-back), interp (the newest field alone).
// Fields: OUTDIR/field_NNNN.pl, the decoder's picture rows.
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../fieldout.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define PITCH 768
static uint8_t plane[PITCH * 576 * 3 / 2];
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }

// ---- synthetic fields ------------------------------------------------------------------------------------------
// The picture as a function of the height h on the screen in field rows (row r of the short field at h = r, of the
// long field at h = r + 0.5, fieldout.h): a still edge (dark above, bright below) at h = 60.3, a bar 6 rows high moving
// down 2.7 rows a field from h = 120 over a smooth texture; an OSD block (white with a black outline) on decoder
// rows 30 .. 37 of both fields (NTSC) or rows 30 .. 37 of the short field and 29 .. 36 of the long one (PAL: one row
// higher, as the OSD chip and the camera count lines). cam_rowoff: the camera's lines likewise (PAL: the long field's
// line k on its row k - 1, both fields the same lines: no interlace).
static double box(double h, double a, double b) {        // the share of the row [h - 0.5, h + 0.5] inside [a, b]
    const double lo = h - 0.5 > a ? h - 0.5 : a, hi = h + 0.5 < b ? h + 0.5 : b;
    return hi > lo ? hi - lo : 0;
}
static double scene(double h, int x, int t) {
    double v = 70 + (x >= 400 ? 15 * sin(x * 0.05) * sin(h * 0.31) : 0);   // (texture only where the bar moves)
    v += 90 * box(h, 60.3, 1e9);                           // (the still edge, each row the mean over its own height)
    if (x >= 400 && x < 700) { const double b0 = 120 + 2.7 * t; v = v * (1 - box(h, b0, b0 + 6)) + 235 * box(h, b0, b0 + 6); }
    return v;
}
static void synth_field(uint8_t *l, int lines, int fa, int vis, int odd, int pal, int t) {
    memset(l, 16, (size_t)lines * FO_COLS);
    for (int r = 0; r < vis; r++) {
        uint8_t *d = l + (size_t)(fa + r) * FO_COLS;
        const double h = pal ? (odd ? r + 1 : r) : (odd ? r + 0.5 : r);    // (PAL: the long field's row r shows line r + 1)
        for (int x = 0; x < FO_COLS; x++) { const double v = scene(h, x, t); d[x] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : lrint(v)); }
        const int orow = r + (pal && odd ? 1 : 0);                           // (the OSD's line count)
        if (orow >= 30 && orow < 38) for (int x = 100; x < 180; x++) d[x] = (orow == 30 || orow == 37 || x < 102 || x >= 178) ? 0 : 235;
    }
}
// the picture's vertical position of a feature in display pixels (720 lines): the centroid of the vertical gradient
// in a window of columns and rows of the source (field rows), measured on the plane (rows / vis per field row)
static double feature_pos(const uint8_t *y, int rows, int vis, int x0, int x1, double h0, double h1) {
    const double k = (double)rows / vis;                   // plane rows per field row
    const int y0 = (int)floor(h0 * k), y1 = (int)ceil(h1 * k);
    double s = 0, sw = 0;
    for (int yy = y0 > 0 ? y0 : 1; yy < y1 && yy < rows; yy++)
        for (int x = x0; x < x1; x++) { const double g = fabs((double)y[(size_t)yy * PITCH + x] - y[(size_t)(yy - 1) * PITCH + x]); s += g * (yy - 0.5); sw += g; }
    return sw > 0 ? (s / sw + 0.5) * 720.0 / rows : 0;
}
// comb: how far rows stick out of both neighbours (mean, levels), in a window
static double comb(const uint8_t *y, int rows, int vis, int x0, int x1, double h0, double h1) {
    const double k = (double)rows / vis; const int y0 = (int)floor(h0 * k), y1 = (int)ceil(h1 * k);
    double s = 0; int n = 0;
    for (int yy = y0 > 1 ? y0 : 1; yy < y1 && yy + 1 < rows; yy++)
        for (int x = x0; x < x1; x++) {
            const int a = y[(size_t)(yy - 1) * PITCH + x], b = y[(size_t)yy * PITCH + x], c = y[(size_t)(yy + 1) * PITCH + x];
            const int up = b - (a > c ? a : c), dn = (a < c ? a : c) - b;
            s += up > 0 ? up : dn > 0 ? dn : 0; n++;
        }
    return n ? s / n : 0;
}
static void synthetic(void) {
    static uint8_t l[320 * FO_COLS], c[320 * FO_COLS];
    memset(c, 128, sizeof c);
    static const char *const mname[3] = {"STEADY OSD", "STEADY PICTURE", "STEADY"};
    for (int pal = 0; pal < 2; pal++) {
        const int fa = pal ? 22 : 20, vis = pal ? 286 : 240;
        printf("%s (camera %s, OSD on the same line count):\n", pal ? "PAL" : "NTSC", pal ? "and OSD counting from the end of the vertical sync, no interlace" : "interlaced");
        for (int mode = 0; mode < 3; mode++) {
            fo_t f; if (fo_init(&f)) { CHECK(0, "fo_init"); return; }
            const fo_view_t v = {0, 0, 0};
            double pe[16], po[16], cb = 0; int n = 0;
            for (int t = 0; t < 16; t++) {
                const int odd = t & 1, lines = (pal ? 312 : 262) + odd;
                synth_field(l, lines, fa, vis, odd, pal, t);
                const int rows = fo_field(&f, mode, &v, plane, plane + (size_t)PITCH * 576, PITCH, l, c, lines, fa, vis, odd, pal, (uint64_t)t + 1);
                CHECK(rows == fo_rows(mode, vis), "rows %d", rows);
                pe[n] = feature_pos(plane, rows, vis, 200, 380, 50, 70);      // the still edge
                po[n] = feature_pos(plane, rows, vis, 101, 179, 27, 34);      // the OSD block's top edge
                if (t >= 2) cb += comb(plane, rows, vis, 420, 680, 116 + 2.7 * t, 130 + 2.7 * t);
                n++;
            }
            double je = 0, jo = 0;
            for (int i = 2; i < n; i++) { je += fabs(pe[i] - pe[i - 1]); jo += fabs(po[i] - po[i - 1]); }
            je /= n - 2; jo /= n - 2; cb /= n - 2;
            printf("  %-15s still edge moves %.2f px, OSD %.2f px between pictures (720-line display); comb on the moving bar %.1f\n", mname[mode], je, jo, cb);
            if (mode == FO_STEADY) { CHECK(je < 0.05 && jo < 0.05, "%s STEADY: edge %.2f OSD %.2f px", pal ? "PAL" : "NTSC", je, jo); CHECK(cb < 6, "STEADY combs %.1f", cb); }
            if (mode == FO_SAME_ROWS) CHECK(jo < 0.05, "%s STEADY OSD: the OSD moves %.2f px", pal ? "PAL" : "NTSC", jo);
            if (mode == FO_BOB && !pal) CHECK(je < 0.2, "NTSC STEADY PICTURE: the interlaced picture moves %.2f px", je);
            fo_free(&f);
        }
        {   // the same moving bar, woven without the fall-back: what STEADY avoids
            fo_t f; fo_init(&f); f.t0 = 255; const fo_view_t v = {0, 0, 0}; double cb = 0;
            for (int t = 0; t < 16; t++) {
                const int odd = t & 1, lines = (pal ? 312 : 262) + odd;
                synth_field(l, lines, fa, vis, odd, pal, t);
                const int rows = fo_field(&f, FO_STEADY, &v, plane, plane + (size_t)PITCH * 576, PITCH, l, c, lines, fa, vis, odd, pal, (uint64_t)t + 1);
                if (t >= 2) cb += comb(plane, rows, vis, 420, 680, 116 + 2.7 * t, 130 + 2.7 * t);
            }
            printf("  %-15s comb on the moving bar %.1f\n", "(weave only)", cb / 14);
            CHECK(cb / 14 > 20, "plain weave should comb (%.1f)", cb / 14);
            fo_free(&f);
        }
    }
    // mirror / flip / negative: STEADY against the plain frame, mirrored and flipped by hand
    {
        fo_t f, g; fo_init(&f); fo_init(&g);
        static uint8_t ref[PITCH * 576 * 3 / 2];
        const fo_view_t v0 = {0, 0, 0}, v1 = {1, 1, 1};
        int bad = 0;
        for (int t = 0; t < 4; t++) {
            const int odd = t & 1, lines = 262 + odd;
            synth_field(l, lines, 20, 240, odd, 0, t);
            for (int i = 0; i < 240 * FO_COLS; i += 7) c[20 * FO_COLS + i] = (uint8_t)(i * 13);
            fo_field(&f, FO_STEADY, &v0, ref, ref + (size_t)PITCH * 576, PITCH, l, c, lines, 20, 240, odd, 0, (uint64_t)t + 1);
            fo_field(&g, FO_STEADY, &v1, plane, plane + (size_t)PITCH * 576, PITCH, l, c, lines, 20, 240, odd, 0, (uint64_t)t + 1);
            for (int yy = 0; yy < 480; yy++) for (int x = 0; x < FO_COLS; x++) bad += plane[(size_t)yy * PITCH + x] != 255 - ref[(size_t)(479 - yy) * PITCH + FO_COLS - 1 - x];
            for (int j = 0; j < 240; j++) for (int x = 0; x < FO_COLS; x += 2) {
                const uint8_t *a = plane + (size_t)PITCH * 576 + (size_t)j * PITCH + x, *b = ref + (size_t)PITCH * 576 + (size_t)(239 - j) * PITCH + FO_COLS - 2 - x;
                bad += a[0] != b[0] || a[1] != b[1];
            }
        }
        CHECK(bad == 0, "STEADY mirrored + flipped + negative differs from the plain one in %d pixels", bad);
        fo_free(&f); fo_free(&g);
    }
    // lowest delay: the rows as they come give the same plane as the whole field (when the parity guess holds)
    {
        static uint8_t ref[PITCH * 576 * 3 / 2];
        fo_t f, g; fo_init(&f); fo_init(&g);
        const fo_view_t v = {0, 0, 0};
        int bad = 0;
        for (int mode = 0; mode < 3; mode++)
            for (int t = 0; t < 6; t++) {
                const int odd = t & 1, pal = t >= 3, fa = pal ? 22 : 20, vis = pal ? 286 : 240, lines = (pal ? 312 : 262) + odd;
                synth_field(l, lines, fa, vis, odd, pal, t);
                fo_field(&f, mode, &v, ref, ref + (size_t)PITCH * 576, PITCH, l, c, lines, fa, vis, odd, pal, (uint64_t)t + 1);
                for (int r = 0; r < vis; r++)
                    fo_line(&g, mode, &v, plane, plane + (size_t)PITCH * 576, PITCH, l + (size_t)(fa + r) * FO_COLS, r ? l + (size_t)(fa + r - 1) * FO_COLS : NULL,
                            c + (size_t)((fa + r) & ~1) * FO_COLS, r, vis, odd, pal);
                fo_keep(&g, l, lines, fa, vis, odd, pal, (uint64_t)t + 1);
                const int rows = fo_rows(mode, vis), r0 = mode == FO_SAME_ROWS && pal && odd ? 1 : 0;   // (moved down: its top row is the one before's)
                if (t == 3) continue;                                           // (PAL's first: the field before was NTSC)
                for (int yy = r0; yy < rows; yy++) for (int x = 0; x < FO_COLS; x++) bad += plane[(size_t)yy * PITCH + x] != ref[(size_t)yy * PITCH + x];
            }
        CHECK(bad == 0, "lowest delay differs from the whole field in %d pixels", bad);
        fo_free(&f); fo_free(&g);
    }
    // flip mode, STEADY, the rows as they come (fo_inc): the plane byte for byte the whole field's, also with rows not
    // handed out, rows and colour changed after they were, the parity guessed wrong, a field lost, the view changed
    {
        static uint8_t ref[PITCH * 576 * 3 / 2], l2[320 * FO_COLS], c2[320 * FO_COLS];
        fo_t f, g; fo_init(&f); fo_init(&g); fo_inc_t s; fo_inc_init(&s);
        int bad = 0, badr = 0; uint64_t no = 0;
        for (int vw = 0; vw < 3; vw++)
            for (int t = 0; t < 12; t++) {
                // (views: plain; mirrored + upside down; upside down + negative, which at t 9 stops being upside down)
                const fo_view_t v = {vw == 1, vw >= 1, vw == 2}, vb = {vw == 1, vw == 1, vw == 2};
                const int odd = t & 1, pal = t >= 7, fa = pal ? 22 : 20, vis = pal ? 286 : 240, lines = (pal ? 312 : 262) + odd;
                no += t == 5 ? 2 : 1;                                           // (t 5: a field lost before it)
                synth_field(l, lines, fa, vis, odd, pal, t + 3 * vw);
                for (int i = 0; i < 320 * FO_COLS; i++) c[i] = (uint8_t)(i * 7 + t * 31);
                memcpy(l2, l, sizeof l2); memcpy(c2, c, sizeof c2);
                for (int i = 0; i < FO_COLS; i++) { l2[(size_t)(fa + 50) * FO_COLS + i] ^= 0x55; c2[(size_t)((fa + 120) & ~1) * FO_COLS + i] ^= 0x33; }   // (changed after)
                const fo_view_t *ve = t == 9 ? &vb : &v;
                const int rr = fo_field(&f, FO_STEADY, ve, ref, ref + (size_t)PITCH * 576, PITCH, l, c, lines, fa, vis, odd, pal, no);
                memset(plane, 0xa5, sizeof plane);
                fo_inc_begin(&s, &g, &v, plane, plane + (size_t)PITCH * 576, PITCH, vis, t == 3 ? !odd : odd, pal);   // (t 3: parity guessed wrong)
                for (int r = 0; r < vis; r++) {
                    if (r % 37 == 5 || r == vis - 1) continue;                  // (not handed out)
                    const uint8_t *src = (r == 50 ? l2 : l) + (size_t)(fa + r) * FO_COLS;
                    fo_inc_line(&s, &g, src, r ? src - FO_COLS : NULL, (r == 120 || r == 121 ? c2 : c) + (size_t)((fa + r) & ~1) * FO_COLS, r);
                }
                const int ri = fo_inc_end(&s, &g, ve, l, c, lines, fa, vis, odd, pal, no);
                badr += ri != rr;
                for (int yy = 0; yy < 2 * vis; yy++) for (int x = 0; x < FO_COLS; x++) bad += plane[(size_t)yy * PITCH + x] != ref[(size_t)yy * PITCH + x];
                for (int j = 0; j < vis; j++) for (int x = 0; x < FO_COLS; x++) bad += plane[(size_t)PITCH * 576 + (size_t)j * PITCH + x] != ref[(size_t)PITCH * 576 + (size_t)j * PITCH + x];
            }
        CHECK(bad == 0 && badr == 0, "rows as they come differ from the whole field in %d bytes (%d row counts)", bad, badr);
        CHECK(s.fields == 36 && s.full == 7 && s.rows_redone > 0, "rows as they come: %lu fields, %lu done whole (7 expected), %lu rows again", s.fields, s.full, s.rows_redone);
        fo_free(&f); fo_free(&g); fo_inc_free(&s);
    }
    // the woven row: every input combination of a few values against the formula
    {
        static uint8_t a[4096], b[4096], p[4096], d[4096];
        int bad = 0;
        for (int t0 = 0; t0 <= 40; t0 += 5) {
            for (int i = 0; i < 4096; i++) { a[i] = (uint8_t)(rand() & 255); b[i] = (uint8_t)(i & 1 ? a[i] + (rand() & 31) - 16 : rand() & 255); p[i] = (uint8_t)(rand() & 255); }
            fo_weave_row(d, a, b, p, 4093, t0);
            for (int i = 0; i < 4093; i++) {
                const int lo = a[i] < b[i] ? a[i] : b[i], hi = a[i] < b[i] ? b[i] : a[i];
                const int e = p[i] > hi ? p[i] - hi : p[i] < lo ? lo - p[i] : 0;
                const double w = e <= t0 ? 0 : e >= t0 + 16 ? 1 : (e - t0) / 16.0;
                const double want = (1 - w) * p[i] + w * ((a[i] + b[i] + 1) >> 1);
                bad += fabs(d[i] - want) > 0.5 + 1e-9;
            }
        }
        CHECK(bad == 0, "woven row off the formula in %d pixels", bad);
    }
}

// ---- a recording through the decoder ------------------------------------------------------------------------------
#include "../../engine/ardsp.h"
static const char *outdir; static int maxf, nf;
static fo_t fos[5]; static const char *const mnames[5] = {"osd", "pic", "steady", "weave", "interp"};
static double tmode[5]; static int tcount;
static void put_plane(const char *name, int n, const uint8_t *y, size_t pitch, int rows, int vis, int odd, int lines) {
    char p[512]; snprintf(p, sizeof p, "%s/%s_%04d.pl", outdir, name, n);
    FILE *f = fopen(p, "wb"); if (!f) return;
    const uint32_t h[4] = {(uint32_t)rows, (uint32_t)vis, (uint32_t)odd, (uint32_t)lines}; fwrite(h, 4, 4, f);
    for (int r = 0; r < rows; r++) fwrite(y + (size_t)r * pitch, 1, FO_COLS, f);
    fclose(f);
}
static ardsp_t *gd;
static void on_field(void *u, const uint8_t *l, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)line_us; (void)parity;
    if (nf >= maxf || lines < 200) return;
    const int fa = pal ? 22 : 20, vis = pal ? 286 : 240, odd = lines & 1;
    const uint8_t *c = ardsp_field_chroma(gd);
    put_plane("field", nf, l + (size_t)fa * FO_COLS, FO_COLS, vis, vis, odd, lines);
    const fo_view_t v = {0, 0, 0};
    for (int m = 0; m < 5; m++) {
        if (m == 4) fos[m].have = 0;                         // (the newest field alone, interpolated)
        const double t0 = now_s();
        const int rows = fo_field(&fos[m], m < 2 ? m : FO_STEADY, &v, plane, plane + (size_t)PITCH * 576, PITCH, l, c, lines, fa, vis, odd, pal, no);
        tmode[m] += now_s() - t0;
        put_plane(mnames[m], nf, plane, PITCH, rows, vis, odd, lines);
    }
    tcount++; nf++;
}
static int replay(const char *path) {
    FILE *in = fopen(path, "rb"); if (!in) { perror(path); return 1; }
    for (int m = 0; m < 5; m++) { fo_init(&fos[m]); if (getenv("FO_T0")) fos[m].t0 = atoi(getenv("FO_T0")); }
    fos[3].t0 = 255;
    ardsp_t *d = ardsp_new(8.4e6, on_field, NULL, NULL); gd = d;
    static uint16_t ln[253 * 16]; static ardsp_smp_t sm[16384]; ardsp_tb3_t tb3; memset(&tb3, 0, sizeof tb3);
    uint32_t h[4];
    while (nf < maxf && fread(h, 4, 4, in) == 4) {
        if (h[0] != 0x33524141u) { fprintf(stderr, "%s: only v3 recordings\n", path); break; }
        uint32_t h2[4]; const uint32_t nl = h[2];
        if (fread(h2, 4, 4, in) != 4 || nl > 253 || fread(ln, 32, nl, in) != nl) break;
        tb3.mode = (int)(h2[2] & 0xff); tb3.ant = (int)(h2[2] >> 16) & 1; tb3.perline = (int)(h2[2] >> 17) & 1; tb3.plmask = (h2[2] >> 18) & 1 ? (int)(0x100 | h2[2] >> 24) : 0;
        const int m3 = ardsp_frame_v3(d, &tb3, ln, (int)nl, h[3], sm, 16384);
        ardsp_push_block(d, sm, m3);
    }
    fclose(in);
    printf("%d fields written to %s; time per field on this machine:", nf, outdir);
    for (int m = 0; m < 5; m++) printf(" %s %.3f ms", mnames[m], tcount ? 1e3 * tmode[m] / tcount : 0);
    printf("\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3) { outdir = argv[2]; maxf = argc > 3 ? atoi(argv[3]) : 60; setenv("ARDSP_BOOTCHK", "1", 0); setenv("ARDSP_BOOTCHK_MHZ", "0.5", 0); return replay(argv[1]); }
    synthetic();
    printf("fieldout_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
