// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// fieldout: one field of the decoder into the picture plane (NV12), as PICTURE > SCREEN > Field display wants it.
// No DRM, no threads: app/main.c calls it from the tracking thread; app/tests/fieldout_test.c runs it on the PC on
// synthetic fields and on recordings through the decoder (the measurements in docs/LATENCY.md, "Field display").
//
// Where the decoder's rows lie (engine/ardsp.c counts each field's rows from its first equalising pulse, the long
// field one row up): row r of the long field (NTSC 263, PAL 313 lines) is half a picture line below row r of the
// short field, by the standard's timing, in both standards. A camera and a flight controller's OSD chip count lines
// from the end of the vertical sync instead (measured on the owner's camera and AT7456E-type OSD, sessions 2026-12-02
// / 2026-12-03: the OSD 0.00 rows apart in NTSC, 1.00 in PAL, the long field's higher). In NTSC the two counts agree;
// with PAL's five-pulse sequences the long field's lines come out one row higher than the short field's.
#ifndef FIELDOUT_H
#define FIELDOUT_H
#include <stddef.h>
#include <stdint.h>

#define FO_COLS 720
#define FO_MAXVIS 288
// the setting's values (UI_SET_FIELD_DISPLAY)
enum { FO_SAME_ROWS = 0,      // STEADY OSD: both fields on the same rows (PAL: as the OSD chip counts them)
       FO_BOB = 1,            // STEADY PICTURE: each field at its own height (bob, as a CRT or a goggle)
       FO_STEADY = 2 };       // STEADY: the newest field woven with the one before, the newest alone where they disagree

typedef struct { int mirror, flip, invert; } fo_view_t;

typedef struct {
    uint8_t *prev, *cur;      // the field before (luma, its visible rows as the decoder had them) and the one being kept
    int have, odd, pal, vis;  // what prev holds
    uint64_t no;              // its number (the decoder's field count)
    int t0;                   // STEADY: a pixel of the field before is woven while it lies at most t0 levels outside the
                              // newest field's rows above and below it; t0 + 16 and more out: the newest field's alone
} fo_t;

int  fo_init(fo_t *f);        // 0 = ok (two buffers of FO_MAXVIS rows)
void fo_free(fo_t *f);
// the plane's rows for a field of vis rows in this mode (STEADY: a whole frame)
static inline int fo_rows(int mode, int vis) { return mode == FO_STEADY ? 2 * vis : vis; }
// rows the field is moved down by in STEADY OSD (and in the recordings) so that lines the camera and the OSD chip
// count alike lie on the same rows: 1 for PAL's long field, else 0
static inline int fo_same_rows_shift(int pal, int odd) { return pal && odd; }
// Field display STEADY PICTURE: the row above's share in quarters (the row moves down by w / 4): the long field's rows
// three quarters down, the short field's a quarter, so the long field lies half a row below the short one, as the
// standard's timing puts it (both blurred alike, and the row above is there already when rows are drawn as they come)
static inline int fo_bob_w(int odd) { return odd ? 3 : 1; }

// A whole field (flip mode): luma rows into y, chroma rows (NV12: one CbCr row per two luma rows) into uv, both with
// this pitch. l / c: the decoder's field (rows from 0; the picture from row fa, vis rows; lines rows in all), odd: the
// field is the long one, no: its number. Returns the rows written (fo_rows). STEADY keeps the field for the next one.
int  fo_field(fo_t *f, int mode, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, const uint8_t *l, const uint8_t *c,
              int lines, int fa, int vis, int odd, int pal, uint64_t no);
// Lowest delay: picture row r (0 .. vis - 1) as it comes, into the buffer on screen. px: the row, above: the row above
// it in the decoder's field (NULL for r = 0), crow: the chroma of its row pair (complete when the pair's even row has
// come). odd: the field's parity as far as it is known (the one before's other).
void fo_line(fo_t *f, int mode, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, const uint8_t *px, const uint8_t *above,
             const uint8_t *crow, int r, int vis, int odd, int pal);
// keep a field as the one before the next (lowest delay; fo_field does it itself)
void fo_keep(fo_t *f, const uint8_t *l, int lines, int fa, int vis, int odd, int pal, uint64_t no);
// STEADY's row between two rows of the newest field (a above, b below) from the field before's row p (n pixels)
void fo_weave_row(uint8_t *d, const uint8_t *a, const uint8_t *b, const uint8_t *p, int n, int t0);

// Flip mode, STEADY, the rows as they come (AA_FLIP_ROWS): the field is written into the buffer being filled while
// it comes in (fo_line's rows, a copy of each kept), so that at its end only what is not as it was is done again: a
// row never handed out (the decoder skips a row with too little data), one changed since, the rows woven next to it;
// the whole field (fo_field) when the parity guessed at its first row was wrong, the field before is not the one to
// weave (a field lost), or the standard / setting / view changed. The plane is then byte for byte fo_field's.
typedef struct {
    int on;                   // a field's rows are being written
    int mode, odd, pal, vis, ok;   // as used at the rows (odd guessed: the one before's other)
    fo_view_t v; uint8_t *y, *uv; size_t pitch;
    uint8_t *cc;              // the chroma each row was written with (FO_MAXVIS rows)
    uint8_t got[FO_MAXVIS];   // row written
    unsigned long fields, full, rows_redone;   // (counts: fields ended, done whole again, rows done again)
} fo_inc_t;
int  fo_inc_init(fo_inc_t *s);
void fo_inc_free(fo_inc_t *s);
void fo_inc_begin(fo_inc_t *s, const fo_t *f, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, int vis, int odd, int pal);
void fo_inc_line(fo_inc_t *s, fo_t *f, const uint8_t *px, const uint8_t *above, const uint8_t *crow, int r);
// the field's end: what fo_field(f, FO_STEADY, v, s->y, s->uv, ...) returns, with the plane as it would leave it
int  fo_inc_end(fo_inc_t *s, fo_t *f, const fo_view_t *v, const uint8_t *l, const uint8_t *c, int lines, int fa, int vis, int odd, int pal, uint64_t no);
#endif
