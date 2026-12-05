// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// fieldout: one field of the decoder into the picture plane (NV12), as PICTURE > SCREEN > Field display wants it
// (app/fieldout.h). The plane is in uncached memory: every row is written once, front to back, and nothing is read
// back from it (the field before, which STEADY needs, is kept in ordinary memory).
//
// STEADY (the default): the plane holds a whole frame, the field's 240 / 286 rows and the field before's between
// them, each on its own frame row: the long field's rows on the odd frame rows, the short field's on the even ones
// (fieldout.h: by the standard's timing the long field lies half a row lower). A still scene and a still OSD then sit
// on the same frame rows in every picture, whatever the camera and the OSD chip do with the half line (an interlaced
// camera, one that sends the same lines in both fields, an OSD on the same line numbers): steady as a woven frame,
// as a capture device that weaves shows them. The field goes out as soon as it is complete, as in the other modes (no
// added delay: the field before is already there). Where the two fields disagree - something moved between them -
// weaving would comb; there the frame row takes the newest field alone, the mean of its rows above and below:
// - a pixel of the field before is kept while it lies within t0 levels of the range spanned by the newest field's
//   pixels above and below it (a still edge, a still OSD: in range; noise: a few levels out),
// - beyond that it fades to the mean of the two over 16 levels (no hard switch to flicker on noise),
// - the field before is used only when it is the one just before, of the other parity, same standard and height
//   (after a lost field, a change of standard, the start: the newest field alone, interpolated).
// The colour: the newest field's (its rows each on the two frame rows of their pair).
// Cost on the tracking thread: twice the luma rows and chroma rows of the other modes written, plus the woven rows'
// arithmetic (NEON: 16 pixels in ~14 instructions) and the copy of the field kept for the next one.
#include "fieldout.h"
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) && !defined(FO_SCALAR)
#define FO_NEON 1
#include <arm_neon.h>
#endif

int fo_init(fo_t *f) {
    memset(f, 0, sizeof *f);
    f->prev = malloc((size_t)FO_MAXVIS * FO_COLS); f->cur = malloc((size_t)FO_MAXVIS * FO_COLS);
    f->t0 = 6;
    if (!f->prev || !f->cur) { fo_free(f); return -1; }
    return 0;
}
void fo_free(fo_t *f) { free(f->prev); free(f->cur); f->prev = f->cur = NULL; f->have = 0; }

static const uint8_t zero_row[FO_COLS];

// one picture row into the plane as the settings want it (mirror, negative); s2: the row above it in the field (bob)
// or NULL, and w its share in quarters (the row moves down by w / 4)
static void put_luma_row(uint8_t *d, const uint8_t *s, const uint8_t *s2, int w, int mir, int inv) {
    if (s2) {                                     // (bob: blended with the row above, in the same pass as the copy)
        uint8_t t[FO_COLS];
        const int w0 = 4 - w;
        for (int xx = 0; xx < FO_COLS; xx++) t[xx] = (uint8_t)((w0 * s[xx] + w * s2[xx] + 2) >> 2);
        put_luma_row(d, t, NULL, 0, mir, inv);
        return;
    }
    if (mir) { if (!inv) for (int xx = 0; xx < FO_COLS; xx++) d[xx] = s[FO_COLS - 1 - xx]; else for (int xx = 0; xx < FO_COLS; xx++) d[xx] = (uint8_t)(255 - s[FO_COLS - 1 - xx]); }
    else if (!inv) memcpy(d, s, FO_COLS); else for (int xx = 0; xx < FO_COLS; xx++) d[xx] = (uint8_t)(255 - s[xx]);
}
static void put_chroma_row(uint8_t *d, const uint8_t *cs, int mir) {
    if (!cs) { memset(d, 128, FO_COLS); return; }
    if (!mir) memcpy(d, cs, FO_COLS);
    else for (int xx = 0; xx < FO_COLS; xx += 2) { d[xx] = cs[FO_COLS - 2 - xx]; d[xx + 1] = cs[FO_COLS - 1 - xx]; }
}

// STEADY's row between two rows of the newest field. Per pixel: lo / hi the newest field's two pixels' range, e how
// far the field before's pixel lies outside it, al = min(max(e - t0, 0), 16) its weight's complement in sixteenths:
// out = (p (16 - al) + m al + 8) / 16 with m = (a + b + 1) / 2. The NEON loop does the same integer operations.
void fo_weave_row(uint8_t *d, const uint8_t *a, const uint8_t *b, const uint8_t *p, int n, int t0) {
    int x = 0;
    const int t = t0 < 0 ? 0 : t0 > 255 ? 255 : t0;
#ifdef FO_NEON
    const uint8x16_t T = vdupq_n_u8((uint8_t)t), S = vdupq_n_u8(16);
    for (; x + 16 <= n; x += 16) {
        const uint8x16_t A = vld1q_u8(a + x), B = vld1q_u8(b + x), P = vld1q_u8(p + x);
        const uint8x16_t lo = vminq_u8(A, B), hi = vmaxq_u8(A, B);
        const uint8x16_t e = vmaxq_u8(vqsubq_u8(P, hi), vqsubq_u8(lo, P));
        const uint8x16_t al = vminq_u8(vqsubq_u8(e, T), S), nal = vsubq_u8(S, al);
        const uint8x16_t m = vrhaddq_u8(A, B);
        uint16x8_t w0 = vmull_u8(vget_low_u8(P), vget_low_u8(nal)), w1 = vmull_high_u8(P, nal);
        w0 = vmlal_u8(w0, vget_low_u8(m), vget_low_u8(al)); w1 = vmlal_high_u8(w1, m, al);
        vst1q_u8(d + x, vcombine_u8(vrshrn_n_u16(w0, 4), vrshrn_n_u16(w1, 4)));
    }
#endif
    for (; x < n; x++) {
        const int A = a[x], B = b[x], P = p[x];
        const int lo = A < B ? A : B, hi = A < B ? B : A;
        const int e1 = P - hi > 0 ? P - hi : 0, e2 = lo - P > 0 ? lo - P : 0, e = e1 > e2 ? e1 : e2;
        int al = e - t > 0 ? e - t : 0; if (al > 16) al = 16;
        const int m = (A + B + 1) >> 1;
        d[x] = (uint8_t)((P * (16 - al) + m * al + 8) >> 4);
    }
}
static void mean_row(uint8_t *d, const uint8_t *a, const uint8_t *b, int n) {
    int x = 0;
#ifdef FO_NEON
    for (; x + 16 <= n; x += 16) vst1q_u8(d + x, vrhaddq_u8(vld1q_u8(a + x), vld1q_u8(b + x)));
#endif
    for (; x < n; x++) d[x] = (uint8_t)((a[x] + b[x] + 1) >> 1);
}
static void mean_row_c(uint8_t *d, const uint8_t *a, const uint8_t *b) { mean_row(d, a, b, FO_COLS); }   // (chroma pairs: the same per byte)

// the field before may be woven with this one
static int prev_fits(const fo_t *f, int vis, int odd, int pal, uint64_t no, int check_no) {
    return f->have && f->vis == vis && f->pal == pal && f->odd != odd && (!check_no || f->no + 1 == no);
}

int fo_field(fo_t *f, int mode, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, const uint8_t *l, const uint8_t *c,
             int lines, int fa, int vis, int odd, int pal, uint64_t no) {
    const int mir = v->mirror, flp = v->flip, inv = v->invert;
    if (vis > FO_MAXVIS) vis = FO_MAXVIS;
#define SRC(s_) ((s_) >= 0 && (s_) < lines ? l + (size_t)(s_) * FO_COLS : zero_row)
#define CSRC(s_) ((s_) >= 0 && (s_) < lines && c ? c + (size_t)((s_) & ~1) * FO_COLS : NULL)
    if (mode != FO_STEADY) {
        // (The tracker stores both fields so that a row holds the same line count in each: fieldout.h.) STEADY OSD:
        // the rows as they are, PAL's long field a row lower. STEADY PICTURE: each field at its own height (fo_bob_w).
        // The offset is that of this field's own parity and goes into its own buffer, so it follows the field that is
        // shown, also when a field is repeated or dropped.
        const int bw = mode == FO_BOB ? fo_bob_w(odd) : 0, sh = mode == FO_SAME_ROWS ? fo_same_rows_shift(pal, odd) : 0;
        for (int r = 0; r < vis; r++) {
            const int src = fa + (flp ? vis - 1 - r : r) - sh;
            uint8_t *d = y + (size_t)r * pitch;
            if (src < 0 || src >= lines) { memset(d, 0, FO_COLS); continue; }
            put_luma_row(d, l + (size_t)src * FO_COLS, bw && src > fa ? l + (size_t)(src - 1) * FO_COLS : NULL, bw, mir, inv);
        }
        for (int j = 0; j < vis / 2; j++) {           // chroma (NV12: one row of 360 CbCr pairs per two luma rows)
            const int s0 = fa + 2 * (flp ? vis / 2 - 1 - j : j);
            uint8_t *d = uv + (size_t)j * pitch;
            if (!sh || s0 - 2 < 0) { put_chroma_row(d, CSRC(s0), mir); continue; }
            // (moved down a row: the pair's colour from the two pairs it now straddles)
            const uint8_t *c0 = CSRC(s0 - 2), *c1 = CSRC(s0);
            uint8_t t[FO_COLS];
            if (c0 && c1) { mean_row_c(t, c0, c1); put_chroma_row(d, t, mir); } else put_chroma_row(d, c0 ? c0 : c1, mir);
        }
        return vis;
    }
    // STEADY: frame row 2 r + odd is the newest field's row r, the other frame rows are made from the field before
    const int R = 2 * vis, ok = prev_fits(f, vis, odd, pal, no, 1);
    uint8_t t[FO_COLS];
    for (int fr = 0; fr < R; fr++) {
        uint8_t *d = y + (size_t)(flp ? R - 1 - fr : fr) * pitch;
        const int r = fr >> 1;
        if ((fr & 1) == odd) {
            const uint8_t *s = SRC(fa + r);
            put_luma_row(d, s, NULL, 0, mir, inv);
            memcpy(f->cur + (size_t)r * FO_COLS, s, FO_COLS);       // (kept for the next field)
            continue;
        }
        // between the newest field's rows above and below (at the picture's edge: the one next to it, twice); the
        // field before's row r lies here (its frame row is 2 r + its parity)
        int ra = odd ? r - 1 : r, rb = odd ? r : r + 1;
        if (ra < 0) ra = rb;
        if (rb >= vis) rb = ra;
        const uint8_t *a = SRC(fa + ra), *b = SRC(fa + rb);
        if (ok) fo_weave_row(t, a, b, f->prev + (size_t)r * FO_COLS, FO_COLS, f->t0);
        else mean_row(t, a, b, FO_COLS);
        put_luma_row(d, t, NULL, 0, mir, inv);
    }
    for (int j = 0; j < vis; j++) put_chroma_row(uv + (size_t)j * pitch, CSRC(fa + (flp ? vis - 1 - j : j)), mir);
    uint8_t *sw = f->prev; f->prev = f->cur; f->cur = sw;
    f->have = 1; f->vis = vis; f->odd = odd; f->pal = pal; f->no = no;
    return R;
#undef SRC
#undef CSRC
}

void fo_keep(fo_t *f, const uint8_t *l, int lines, int fa, int vis, int odd, int pal, uint64_t no) {
    if (vis > FO_MAXVIS) vis = FO_MAXVIS;
    for (int r = 0; r < vis; r++) memcpy(f->prev + (size_t)r * FO_COLS, fa + r < lines ? l + (size_t)(fa + r) * FO_COLS : zero_row, FO_COLS);
    f->have = 1; f->vis = vis; f->odd = odd; f->pal = pal; f->no = no;
}

void fo_line(fo_t *f, int mode, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, const uint8_t *px, const uint8_t *above,
             const uint8_t *crow, int r, int vis, int odd, int pal) {
    const int mir = v->mirror, flp = v->flip, inv = v->invert;
    if (vis > FO_MAXVIS) vis = FO_MAXVIS;
    if (r < 0 || r >= vis) return;
    if (mode != FO_STEADY) {
        const int rr = r + (mode == FO_SAME_ROWS ? fo_same_rows_shift(pal, odd) : 0);
        if (rr >= vis) return;
        const int bw = mode == FO_BOB && r > 0 && above ? fo_bob_w(odd) : 0;
        put_luma_row(y + (size_t)(flp ? vis - 1 - rr : rr) * pitch, px, bw ? above : NULL, bw, mir, inv);
        if (!(r & 1)) {                                // the colour of a row pair is made on its even row: complete now
            const int j = flp ? vis / 2 - 1 - r / 2 : r / 2;
            if (j >= 0 && j < vis / 2) put_chroma_row(uv + (size_t)j * pitch, crow, mir);
        }
        return;
    }
    const int R = 2 * vis, ok = prev_fits(f, vis, odd, pal, 0, 0);
    uint8_t t[FO_COLS];
#define OUT(fr_) (y + (size_t)(flp ? R - 1 - (fr_) : (fr_)) * pitch)
    put_luma_row(OUT(2 * r + odd), px, NULL, 0, mir, inv);
    // the frame row between this row and the one above (both of this field now): the long field's frame row 2 r has
    // the short field's row r there, the short field's 2 r - 1 the long field's row r - 1; below the short field's
    // last row, the long field's last
    for (int k = 0; k < 2; k++) {
        int fr, pr; const uint8_t *a, *b;
        if (k == 0) { if (odd) { fr = 2 * r; pr = r; a = r > 0 && above ? above : px; } else { if (r == 0 || !above) continue; fr = 2 * r - 1; pr = r - 1; a = above; } b = px; }
        else { if (odd || r != vis - 1) continue; fr = 2 * r + 1; pr = r; a = b = px; }
        if (ok) fo_weave_row(t, a, b, f->prev + (size_t)pr * FO_COLS, FO_COLS, f->t0); else mean_row(t, a, b, FO_COLS);
        put_luma_row(OUT(fr), t, NULL, 0, mir, inv);
    }
    put_chroma_row(uv + (size_t)(flp ? vis - 1 - r : r) * pitch, crow, mir);
#undef OUT
}

// ---- flip mode, STEADY, the rows as they come (fieldout.h) ----
int fo_inc_init(fo_inc_t *s) {
    memset(s, 0, sizeof *s);
    s->cc = malloc((size_t)FO_MAXVIS * FO_COLS);
    return s->cc ? 0 : -1;
}
void fo_inc_free(fo_inc_t *s) { free(s->cc); s->cc = NULL; s->on = 0; }
void fo_inc_begin(fo_inc_t *s, const fo_t *f, const fo_view_t *v, uint8_t *y, uint8_t *uv, size_t pitch, int vis, int odd, int pal) {
    if (vis > FO_MAXVIS) vis = FO_MAXVIS;
    s->on = 1; s->mode = FO_STEADY; s->odd = odd; s->pal = pal; s->vis = vis; s->v = *v; s->y = y; s->uv = uv; s->pitch = pitch;
    s->ok = prev_fits(f, vis, odd, pal, 0, 0);
    memset(s->got, 0, sizeof s->got);
}
void fo_inc_line(fo_inc_t *s, fo_t *f, const uint8_t *px, const uint8_t *above, const uint8_t *crow, int r) {
    if (!s->on || r < 0 || r >= s->vis) return;
    // (the row above as it was kept, which the end compares; one not handed out is done again with this one)
    if (r > 0 && s->got[r - 1]) above = f->cur + (size_t)(r - 1) * FO_COLS;
    fo_line(f, s->mode, &s->v, s->y, s->uv, s->pitch, px, above, crow, r, s->vis, s->odd, s->pal);
    memcpy(f->cur + (size_t)r * FO_COLS, px, FO_COLS);
    if (crow) memcpy(s->cc + (size_t)r * FO_COLS, crow, FO_COLS); else memset(s->cc + (size_t)r * FO_COLS, 128, FO_COLS);
    s->got[r] = 1;
}
int fo_inc_end(fo_inc_t *s, fo_t *f, const fo_view_t *v, const uint8_t *l, const uint8_t *c, int lines, int fa, int vis, int odd, int pal, uint64_t no) {
    if (vis > FO_MAXVIS) vis = FO_MAXVIS;
    s->on = 0; s->fields++;
    if (s->odd != odd || s->pal != pal || s->vis != vis || s->v.mirror != v->mirror || s->v.flip != v->flip || s->v.invert != v->invert ||
        s->ok != prev_fits(f, vis, odd, pal, no, 1) || !c || fa < 0 || fa + vis > lines) {
        s->full++;
        return fo_field(f, FO_STEADY, v, s->y, s->uv, s->pitch, l, c, lines, fa, vis, odd, pal, no);
    }
    // rows not as they were written: done again, with the row below them (it is woven with them)
    uint8_t need[FO_MAXVIS + 1]; memset(need, 0, sizeof need);
    for (int r = 0; r < vis; r++) {
        const uint8_t *src = l + (size_t)(fa + r) * FO_COLS, *cs = c + (size_t)((fa + r) & ~1) * FO_COLS;
        uint8_t *kp = f->cur + (size_t)r * FO_COLS, *kc = s->cc + (size_t)r * FO_COLS;
        if (s->got[r] && !memcmp(src, kp, FO_COLS) && !memcmp(cs, kc, FO_COLS)) continue;
        memcpy(kp, src, FO_COLS); memcpy(kc, cs, FO_COLS);
        need[r] = need[r + 1] = 1;
    }
    for (int r = 0; r < vis; r++) {
        if (!need[r]) continue;
        fo_line(f, FO_STEADY, v, s->y, s->uv, s->pitch, f->cur + (size_t)r * FO_COLS, r ? f->cur + (size_t)(r - 1) * FO_COLS : NULL,
                s->cc + (size_t)r * FO_COLS, r, vis, odd, pal);
        s->rows_redone++;
    }
    uint8_t *sw = f->prev; f->prev = f->cur; f->cur = sw;
    f->have = 1; f->vis = vis; f->odd = odd; f->pal = pal; f->no = no;
    return 2 * vis;
}
