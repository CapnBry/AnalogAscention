// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Software drawing for the AnalogAscention UI. See osd.h. */
#include "osd.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "third_party/stb_truetype.h"
#include "font/font_data.h"

#define SUBPIX      4          /* horizontal sub-pixel positions per glyph */
#define HASH_SLOTS  8192       /* power of two */
#define MAX_GLYPHS  6000       /* flush the cache beyond this */
#define BLOCK_BYTES (256 * 1024)
#define MAX_BLOCKS  32         /* 8 MiB of glyph bitmaps at most */

typedef struct {
    uint64_t key;              /* 0 = empty */
    int16_t  w, h, xoff, yoff;
    float    adv;              /* advance in pixels */
    uint8_t *bm;
} glyph_t;

struct osd {
    stbtt_fontinfo font[OSD_NFONTS];
    const unsigned char *fdata[OSD_NFONTS];   /* TTF in use */
    glyph_t  slot[HASH_SLOTS];
    int      nglyphs, flushes;
    uint8_t *block[MAX_BLOCKS];
    int      nblocks, cur_block, cur_used;
    int      cx0, cy0, cx1, cy1;   /* clip */
    uint8_t  cov_lut[256];
};

/* ------------------------------------------------------------------ helpers */

static inline uint32_t mul255(uint32_t a, uint32_t b)   /* a*b/255, rounded */
{
    uint32_t x = a * b + 128;
    return (x + (x >> 8)) >> 8;
}

/* dst = src + dst * (255 - sa) / 255, src premultiplied */
static inline uint32_t over(uint32_t dst, uint32_t src, uint32_t inv)
{
    uint32_t rb = (dst & 0x00FF00FFu) * inv + 0x00800080u;
    uint32_t ag = ((dst >> 8) & 0x00FF00FFu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    ag = ((ag + ((ag >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    return src + (rb | (ag << 8));
}

static inline uint32_t premul(uint32_t argb, uint32_t a)    /* straight rgb with alpha a -> premultiplied */
{
    uint32_t r = (argb >> 16) & 255, g = (argb >> 8) & 255, b = argb & 255;
    return (a << 24) | (mul255(r, a) << 16) | (mul255(g, a) << 8) | mul255(b, a);
}

static void clip_rect(const osd_t *o, const ui_surface_t *s, int *x0, int *y0, int *x1, int *y1)
{
    int cx0 = 0, cy0 = 0, cx1 = s->w, cy1 = s->h;
    if (o) {
        if (o->cx0 > cx0) cx0 = o->cx0;
        if (o->cy0 > cy0) cy0 = o->cy0;
        if (o->cx1 < cx1) cx1 = o->cx1;
        if (o->cy1 < cy1) cy1 = o->cy1;
    }
    if (*x0 < cx0) *x0 = cx0;
    if (*y0 < cy0) *y0 = cy0;
    if (*x1 > cx1) *x1 = cx1;
    if (*y1 > cy1) *y1 = cy1;
}

/* ------------------------------------------------------------------ setup */

osd_t *osd_new(void)
{
    osd_t *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    const unsigned char *data[OSD_NFONTS] = { chakra_semibold_ttf, chakra_bold_ttf };
    for (int i = 0; i < OSD_NFONTS; i++) {
        if (!stbtt_InitFont(&o->font[i], data[i], stbtt_GetFontOffsetForIndex(data[i], 0))) {
            free(o);
            return NULL;
        }
        o->fdata[i] = data[i];
    }
    /* Slight darkening curve for coverage: linear blending of light text on a dark panel looks
     * thinner than a browser's text; this brings the weight closer to the design renders. */
    for (int i = 0; i < 256; i++)
        o->cov_lut[i] = (uint8_t)lrintf(255.0f * powf(i / 255.0f, 0.80f));
    osd_noclip(o);
    return o;
}

static void cache_flush(osd_t *o)
{
    memset(o->slot, 0, sizeof o->slot);
    o->nglyphs = 0;
    o->cur_block = 0;
    o->cur_used = 0;
    o->flushes++;
}

int osd_set_font(osd_t *o, int which, const unsigned char *ttf, int size)
{
    static const unsigned char *builtin[OSD_NFONTS] = { chakra_semibold_ttf, chakra_bold_ttf };
    if (which < 0 || which >= OSD_NFONTS) return -1;
    int r = 0;
    if (!ttf) ttf = builtin[which];
    if (ttf == o->fdata[which]) return 0;
    stbtt_fontinfo fi;
    int off = (size > 0 && size < 12) ? -1 : stbtt_GetFontOffsetForIndex(ttf, 0);
    if (off < 0 || (size > 0 && off >= size) || !stbtt_InitFont(&fi, ttf, off)) {
        r = -1;                                   /* unreadable: use the built-in face */
        ttf = builtin[which];
        if (ttf == o->fdata[which]) return r;
        stbtt_InitFont(&fi, ttf, stbtt_GetFontOffsetForIndex(ttf, 0));
    }
    o->font[which] = fi;
    o->fdata[which] = ttf;
    int fl = o->flushes;
    cache_flush(o);                               /* the cached glyphs belong to the old face */
    o->flushes = fl;
    return r;
}

void osd_free(osd_t *o)
{
    if (!o) return;
    for (int i = 0; i < o->nblocks; i++) free(o->block[i]);
    free(o);
}

void osd_clip(osd_t *o, int x0, int y0, int x1, int y1)
{
    o->cx0 = x0; o->cy0 = y0; o->cx1 = x1; o->cy1 = y1;
}

void osd_noclip(osd_t *o)
{
    o->cx0 = o->cy0 = -0x3fffffff;
    o->cx1 = o->cy1 = 0x3fffffff;
}

void osd_cache_stats(const osd_t *o, int *glyphs, int *bytes, int *flushes)
{
    if (glyphs) *glyphs = o->nglyphs;
    if (bytes) *bytes = o->nblocks * BLOCK_BYTES;
    if (flushes) *flushes = o->flushes;
}

/* ------------------------------------------------------------------ glyph cache */

static uint8_t *arena_alloc(osd_t *o, int n)
{
    if (n > BLOCK_BYTES) return NULL;
    if (o->nblocks == 0 || o->cur_used + n > BLOCK_BYTES) {
        if (o->nblocks > 0 && o->cur_block + 1 < o->nblocks) {
            o->cur_block++;
        } else {
            if (o->nblocks == MAX_BLOCKS) return NULL;
            uint8_t *b = malloc(BLOCK_BYTES);
            if (!b) return NULL;
            o->block[o->nblocks] = b;
            o->cur_block = o->nblocks++;
        }
        o->cur_used = 0;
    }
    uint8_t *p = o->block[o->cur_block] + o->cur_used;
    o->cur_used += n;
    return p;
}

static const glyph_t *glyph_get(osd_t *o, int font, int px, int sub, uint32_t cp)
{
    if (px < 1) px = 1;
    if (px > 255) px = 255;
    uint64_t key = ((uint64_t)(font + 1) << 40) | ((uint64_t)px << 32) | ((uint64_t)sub << 24) | cp;
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (HASH_SLOTS - 1);
    for (;;) {
        glyph_t *g = &o->slot[h];
        if (g->key == key) return g;
        if (g->key == 0) break;
        h = (h + 1) & (HASH_SLOTS - 1);
    }
    if (o->nglyphs >= MAX_GLYPHS) {
        cache_flush(o);
        return glyph_get(o, font, px, sub, cp);
    }
    const stbtt_fontinfo *f = &o->font[font];
    int gi = stbtt_FindGlyphIndex(f, (int)cp);
    if (gi == 0 && cp != '?') gi = stbtt_FindGlyphIndex(f, '?');
    float scale = stbtt_ScaleForMappingEmToPixels(f, (float)px);
    float shift = (float)sub / SUBPIX;
    int adv, lsb, x0, y0, x1, y1;
    stbtt_GetGlyphHMetrics(f, gi, &adv, &lsb);
    stbtt_GetGlyphBitmapBoxSubpixel(f, gi, scale, scale, shift, 0.0f, &x0, &y0, &x1, &y1);
    glyph_t ng;
    memset(&ng, 0, sizeof ng);
    ng.key = key;
    ng.adv = adv * scale;
    ng.w = (int16_t)(x1 - x0);
    ng.h = (int16_t)(y1 - y0);
    ng.xoff = (int16_t)x0;
    ng.yoff = (int16_t)y0;
    if (ng.w > 0 && ng.h > 0) {
        ng.bm = arena_alloc(o, ng.w * ng.h);
        if (!ng.bm) {                      /* arena full: start over */
            cache_flush(o);
            return glyph_get(o, font, px, sub, cp);
        }
        stbtt_MakeGlyphBitmapSubpixel(f, ng.bm, ng.w, ng.h, ng.w, scale, scale, shift, 0.0f, gi);
        for (int i = 0; i < ng.w * ng.h; i++) ng.bm[i] = o->cov_lut[ng.bm[i]];
    } else {
        ng.w = ng.h = 0;
    }
    o->slot[h] = ng;
    o->nglyphs++;
    return &o->slot[h];
}

/* ------------------------------------------------------------------ UTF-8 */

static uint32_t utf8_next(const char **ps, const char *end)
{
    const unsigned char *s = (const unsigned char *)*ps;
    uint32_t c = *s++;
    if (c >= 0xC0 && c < 0xE0 && (const char *)s < end) {
        c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
    } else if (c >= 0xE0 && c < 0xF0 && (const char *)s + 1 < end) {
        c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F);
        s += 2;
    } else if (c >= 0xF0 && (const char *)s + 2 < end) {
        c = ((c & 0x07) << 18) | ((s[0] & 0x3F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        s += 3;
    } else if (c >= 0x80) {
        c = '?';
    }
    *ps = (const char *)s;
    return c;
}

/* ------------------------------------------------------------------ drawing */

void osd_clear(ui_surface_t *s, uint32_t argb)
{
    uint32_t v = premul(argb, argb >> 24);
    for (int y = 0; y < s->h; y++) {
        uint32_t *row = s->px + (size_t)y * s->pitch_px;
        if (v == 0) {
            memset(row, 0, (size_t)s->w * 4);
        } else {
            for (int x = 0; x < s->w; x++) row[x] = v;
        }
    }
}

void osd_fill(osd_t *o, ui_surface_t *s, int x, int y, int w, int h, uint32_t argb)
{
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    clip_rect(o, s, &x0, &y0, &x1, &y1);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t a = argb >> 24;
    if (a == 0) return;
    uint32_t src = premul(argb, a), inv = 255 - a;
    /* Translucent fills mostly land on a uniform colour (a panel over transparent, a cell over a
     * panel): remember the last destination value and its result instead of blending again. */
    uint32_t last_in = 0, last_out = src;      /* over(0, src) == src */
    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = s->px + (size_t)yy * s->pitch_px;
        if (a == 255) {
            for (int xx = x0; xx < x1; xx++) row[xx] = src;
        } else {
            for (int xx = x0; xx < x1; xx++) {
                uint32_t d = row[xx];
                if (d != last_in) {
                    last_in = d;
                    last_out = over(d, src, inv);
                }
                row[xx] = last_out;
            }
        }
    }
}

static uint32_t with_alpha(uint32_t argb, float cov)
{
    float a = (float)(argb >> 24) * cov;
    uint32_t ai = a <= 0 ? 0 : (a >= 255 ? 255 : (uint32_t)(a + 0.5f));
    return (ai << 24) | (argb & 0x00FFFFFFu);
}

void osd_triangle_right(osd_t *o, ui_surface_t *s, float x, float y, float w, float h, uint32_t argb)
{
    if (w <= 0 || h <= 0) return;
    int xs = (int)lrintf(x);
    int y0 = (int)floorf(y), y1 = (int)ceilf(y + h);
    float mid = y + h / 2;
    for (int yy = y0; yy < y1; yy++) {
        float top = yy > y ? (float)yy : y, bot = yy + 1 < y + h ? (float)(yy + 1) : y + h;
        if (bot <= top) continue;
        float cy = (top + bot) / 2;
        float t = 1.0f - fabsf(cy - mid) / (h / 2);
        if (t <= 0) continue;
        float xe = x + w * t;
        int xf = (int)floorf(xe);
        float vcov = bot - top;
        if (xf > xs) osd_fill(o, s, xs, yy, xf - xs, 1, with_alpha(argb, vcov));
        if (xf >= xs) osd_fill(o, s, xf, yy, 1, 1, with_alpha(argb, vcov * (xe - xf)));
    }
}

void osd_frame(osd_t *o, ui_surface_t *s, int x, int y, int w, int h, int t, uint32_t argb)
{
    if (t <= 0) return;
    if (2 * t >= w || 2 * t >= h) {
        osd_fill(o, s, x, y, w, h, argb);
        return;
    }
    osd_fill(o, s, x, y, w, t, argb);
    osd_fill(o, s, x, y + h - t, w, t, argb);
    osd_fill(o, s, x, y + t, t, h - 2 * t, argb);
    osd_fill(o, s, x + w - t, y + t, t, h - 2 * t, argb);
}

static void blit_glyph(osd_t *o, ui_surface_t *s, const glyph_t *g, int gx, int gy, uint32_t argb)
{
    int x0 = gx, y0 = gy, x1 = gx + g->w, y1 = gy + g->h;
    clip_rect(o, s, &x0, &y0, &x1, &y1);
    if (x0 >= x1 || y0 >= y1) return;
    uint32_t ca = argb >> 24;
    uint32_t r = (argb >> 16) & 255, gg = (argb >> 8) & 255, b = argb & 255;
    uint32_t full = premul(argb, ca);
    for (int y = y0; y < y1; y++) {
        const uint8_t *src = g->bm + (size_t)(y - gy) * g->w + (x0 - gx);
        uint32_t *row = s->px + (size_t)y * s->pitch_px;
        for (int x = x0; x < x1; x++) {
            uint32_t c = *src++;
            if (!c) continue;
            uint32_t a = (ca == 255) ? c : mul255(ca, c);
            if (a == 255) {
                row[x] = full;
            } else {
                uint32_t p = (a << 24) | (mul255(r, a) << 16) | (mul255(gg, a) << 8) | mul255(b, a);
                row[x] = over(row[x], p, 255 - a);
            }
        }
    }
}

float osd_text(osd_t *o, ui_surface_t *s, int font, float px, float ls, float x, float y, uint32_t argb, const char *str)
{
    int ipx = (int)lrintf(px);
    const char *p = str, *end = str + strlen(str);
    float pen = x;
    int by = (int)lrintf(y);
    while (p < end) {
        uint32_t cp = utf8_next(&p, end);
        float fx = floorf(pen);
        int sub = (int)((pen - fx) * SUBPIX);
        if (sub >= SUBPIX) sub = SUBPIX - 1;
        const glyph_t *g = glyph_get(o, font, ipx, sub, cp);
        if (g->w > 0) blit_glyph(o, s, g, (int)fx + g->xoff, by + g->yoff, argb);
        pen += g->adv;
        if (p < end) pen += ls;
    }
    return pen;
}

float osd_text_width_n(osd_t *o, int font, float px, float ls, const char *str, int n)
{
    int ipx = (int)lrintf(px);
    const char *p = str, *end = str + n;
    float w = 0;
    while (p < end) {
        uint32_t cp = utf8_next(&p, end);
        w += glyph_get(o, font, ipx, 0, cp)->adv;
        if (p < end) w += ls;
    }
    return w;
}

float osd_text_width(osd_t *o, int font, float px, float ls, const char *str)
{
    return osd_text_width_n(o, font, px, ls, str, (int)strlen(str));
}
